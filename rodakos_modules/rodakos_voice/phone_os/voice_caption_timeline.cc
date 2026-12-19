#include "phone_os/voice_caption_timeline.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace rodakos {
namespace {

bool IsSpaceByte(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool IsAsciiDigit(char ch) {
    return ch >= '0' && ch <= '9';
}

std::string_view TrimSpaces(std::string_view text) {
    while (!text.empty() && IsSpaceByte(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && IsSpaceByte(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

uint32_t NextCodePoint(std::string_view text, size_t& index) {
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80) {
        ++index;
        return lead;
    }
    size_t width = 1;
    uint32_t cp = lead;
    if ((lead & 0xE0) == 0xC0) {
        width = 2;
        cp = lead & 0x1Fu;
    } else if ((lead & 0xF0) == 0xE0) {
        width = 3;
        cp = lead & 0x0Fu;
    } else if ((lead & 0xF8) == 0xF0) {
        width = 4;
        cp = lead & 0x07u;
    } else {
        ++index;
        return lead;
    }
    if (index + width > text.size()) {
        ++index;
        return lead;
    }
    for (size_t i = 1; i < width; ++i) {
        const unsigned char cont = static_cast<unsigned char>(text[index + i]);
        if ((cont & 0xC0) != 0x80) {
            ++index;
            return lead;
        }
        cp = (cp << 6) | (cont & 0x3Fu);
    }
    index += width;
    return cp;
}

size_t CodePointUnits(uint32_t cp) {
    return cp < 0x80 ? 1 : 2;
}

size_t MeasureDisplayUnits(std::string_view text) {
    size_t units = 0;
    size_t index = 0;
    while (index < text.size()) {
        units += CodePointUnits(NextCodePoint(text, index));
    }
    return units;
}

bool IsClosingMark(uint32_t cp) {
    return cp == 0x201Du || cp == 0x2019u || cp == 0x300Du || cp == 0x300Fu ||
           cp == 0x300Bu || cp == 0x3011u || cp == 0xFF09u || cp == ')' ||
           cp == ']' || cp == '"' || cp == '\'';
}

// Picks a byte offset in `text` that splits off at most `max_units` half-width units while keeping
// at least `min_tail_units` for the remainder. Prefers clause punctuation over spaces over CJK
// character boundaries, and avoids splitting inside ASCII tokens whenever possible.
size_t ChooseSplitOffset(std::string_view text, size_t total_units, size_t ideal_units,
                         size_t max_units) {
    constexpr size_t kMinHeadUnits = 12;
    constexpr size_t kMinTailUnits = 10;

    struct Candidate {
        size_t offset = 0;
        size_t distance = SIZE_MAX;
    };
    Candidate best_by_tier[5];

    auto consider = [&](int tier, size_t offset, size_t head_units) {
        if (offset == 0 || offset >= text.size()) return;
        if (head_units < kMinHeadUnits || head_units > max_units) return;
        if (total_units <= head_units || total_units - head_units < kMinTailUnits) return;
        if (TrimSpaces(text.substr(offset)).empty()) return;
        const size_t distance = head_units >= ideal_units ? (head_units - ideal_units)
                                                          : (ideal_units - head_units);
        if (distance < best_by_tier[tier].distance) {
            best_by_tier[tier] = Candidate{offset, distance};
        }
    };

    size_t units = 0;
    size_t index = 0;
    while (index < text.size()) {
        const size_t cp_start = index;
        const uint32_t cp = NextCodePoint(text, index);
        units += CodePointUnits(cp);
        if (units > max_units) break;

        size_t after = index;
        size_t after_units = units;
        while (after < text.size()) {
            size_t peek = after;
            const uint32_t next_cp = NextCodePoint(text, peek);
            if (!IsClosingMark(next_cp)) break;
            if (after_units + CodePointUnits(next_cp) > max_units) break;
            after_units += CodePointUnits(next_cp);
            after = peek;
        }

        const bool between_digits =
            cp_start > 0 && index < text.size() &&
            IsAsciiDigit(text[cp_start - 1]) && IsAsciiDigit(text[index]);

        if (cp == 0x3002u || cp == 0xFF01u || cp == 0xFF1Fu || cp == 0xFF1Bu ||
            cp == '!' || cp == '?' || cp == ';' || (cp == '.' && !between_digits)) {
            consider(0, after, after_units);
        } else if (cp == 0xFF0Cu || cp == 0x3001u || cp == 0xFF1Au ||
                   cp == ':' || (cp == ',' && !between_digits)) {
            consider(1, after, after_units);
        } else if (cp == ' ' || cp == '\t' || cp == '\n') {
            consider(2, index, units);
        }

        if (index < text.size()) {
            const unsigned char prev_byte = static_cast<unsigned char>(text[index - 1]);
            const unsigned char next_byte = static_cast<unsigned char>(text[index]);
            const bool inside_ascii_token =
                prev_byte < 0x80 && !IsSpaceByte(static_cast<char>(prev_byte)) &&
                next_byte < 0x80 && !IsSpaceByte(static_cast<char>(next_byte));
            consider(inside_ascii_token ? 4 : 3, index, units);
        }
    }

    for (const Candidate& candidate : best_by_tier) {
        if (candidate.offset != 0) {
            return candidate.offset;
        }
    }
    return 0;
}

}  // namespace

void VoiceCaptionTimeline::Begin(uint32_t playback_epoch, std::string fallback_text) {
    Reset();
    active_ = true;
    epoch_ = playback_epoch;
    fallback_text_ = std::move(fallback_text);
    fallback_pending_ = !fallback_text_.empty();
}

void VoiceCaptionTimeline::Reset() {
    active_ = false;
    epoch_ = 0;
    written_seq_ = 0;
    fallback_pending_ = false;
    fallback_text_.clear();
    current_text_.clear();
    cues_.clear();
}

bool VoiceCaptionTimeline::AddCue(uint32_t playback_epoch, uint32_t first_audio_seq,
                                  uint32_t last_audio_seq, std::string text) {
    if (!active_ || playback_epoch != epoch_ || first_audio_seq == 0 ||
        first_audio_seq > last_audio_seq || text.empty() || last_audio_seq <= written_seq_) {
        return false;
    }
    // Cues are the server's sentences, in order. One that starts at or before a queued cue is a
    // replay and is dropped.
    if (!cues_.empty() && first_audio_seq <= cues_.back().last_audio_seq) {
        return false;
    }
    // Any cue, even a later one, means this reply is captioned: the whole-reply fallback would
    // only repeat it.
    fallback_pending_ = false;
    fallback_text_.clear();
    if (cues_.size() >= kMaxPendingCues) {
        cues_.pop_front();
    }

    Cue cue;
    cue.first_audio_seq = first_audio_seq;
    cue.last_audio_seq = last_audio_seq;

    const uint64_t total_frames =
        static_cast<uint64_t>(last_audio_seq) - static_cast<uint64_t>(first_audio_seq) + 1;
    const size_t max_segments = static_cast<size_t>(
        std::min<uint64_t>(kMaxSegmentsPerCue, total_frames));

    std::string_view remaining = TrimSpaces(text);
    std::string_view pieces[kMaxSegmentsPerCue];
    size_t piece_units[kMaxSegmentsPerCue] = {};
    size_t piece_count = 0;

    if (remaining.empty()) {
        pieces[0] = text;
        piece_units[0] = std::max<size_t>(1, MeasureDisplayUnits(text));
        piece_count = 1;
    } else {
        while (piece_count + 1 < max_segments) {
            const size_t rem_units = MeasureDisplayUnits(remaining);
            if (rem_units <= kMaxCueDisplayUnits) {
                break;
            }
            const size_t slots_left = max_segments - piece_count;
            const size_t needed = std::min(
                slots_left,
                (rem_units + kMaxCueDisplayUnits - 1) / kMaxCueDisplayUnits);
            const size_t ideal_units = std::min(kMaxCueDisplayUnits, rem_units / needed);
            const size_t split_at =
                ChooseSplitOffset(remaining, rem_units, ideal_units, kMaxCueDisplayUnits);
            if (split_at == 0) {
                break;
            }
            const std::string_view head = TrimSpaces(remaining.substr(0, split_at));
            const std::string_view tail = TrimSpaces(remaining.substr(split_at));
            if (head.empty() || tail.empty()) {
                break;
            }
            pieces[piece_count] = head;
            piece_units[piece_count] = std::max<size_t>(1, MeasureDisplayUnits(head));
            ++piece_count;
            remaining = tail;
        }
        pieces[piece_count] = remaining;
        piece_units[piece_count] = std::max<size_t>(1, MeasureDisplayUnits(remaining));
        ++piece_count;
    }

    if (piece_count == 1 && pieces[0].size() == text.size()) {
        cue.segments[0] = Segment{first_audio_seq, last_audio_seq, std::move(text)};
        cue.segment_count = 1;
    } else {
        size_t rem_units = 0;
        for (size_t i = 0; i < piece_count; ++i) {
            rem_units += piece_units[i];
        }
        uint32_t cur_seq = first_audio_seq;
        for (size_t i = 0; i < piece_count; ++i) {
            uint32_t seg_last = last_audio_seq;
            if (i + 1 < piece_count) {
                const uint64_t rem_frames =
                    static_cast<uint64_t>(last_audio_seq) - static_cast<uint64_t>(cur_seq) + 1;
                const uint64_t min_for_rest = piece_count - 1 - i;
                uint64_t span = 1;
                if (rem_units > 0 && rem_frames > min_for_rest) {
                    span = (rem_frames * piece_units[i] + rem_units / 2) / rem_units;
                    span = std::max<uint64_t>(1, std::min<uint64_t>(span, rem_frames - min_for_rest));
                }
                seg_last = cur_seq + static_cast<uint32_t>(span - 1);
            }
            cue.segments[i] = Segment{cur_seq, seg_last, std::string(pieces[i])};
            cur_seq = seg_last + 1;
            rem_units -= piece_units[i];
        }
        cue.segment_count = static_cast<uint8_t>(piece_count);
    }

    cues_.push_back(std::move(cue));
    return true;
}

bool VoiceCaptionTimeline::Advance(uint32_t playback_epoch, uint32_t audio_seq) {
    if (!active_ || playback_epoch != epoch_ || audio_seq == 0) {
        return false;
    }
    if (audio_seq > written_seq_) {
        written_seq_ = audio_seq;
    }
    if (fallback_pending_) {
        fallback_pending_ = false;
        current_text_ = std::move(fallback_text_);
        fallback_text_.clear();
        return true;
    }
    // Cues whose frames all played before this one were missed, for example because the first
    // frames of a sentence were lost; skip them.
    while (!cues_.empty() && cues_.front().last_audio_seq < audio_seq) {
        cues_.pop_front();
    }
    if (cues_.empty()) {
        return false;
    }
    Cue& front = cues_.front();
    while (front.next_segment < front.segment_count &&
           front.segments[front.next_segment].last_audio_seq < audio_seq) {
        ++front.next_segment;
    }
    if (front.next_segment >= front.segment_count) {
        cues_.pop_front();
        return false;
    }
    Segment& segment = front.segments[front.next_segment];
    if (segment.first_audio_seq > audio_seq) {
        return false;
    }
    const bool changed = current_text_ != segment.text;
    current_text_ = std::move(segment.text);
    ++front.next_segment;
    if (front.next_segment >= front.segment_count) {
        cues_.pop_front();
    }
    return changed;
}

}  // namespace rodakos
