#pragma once

#include "deckavox/asr/streaming_asr.hpp"

#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace deckavox::asr {

// Reconciles streaming partial ASR hypotheses without duplicating in-flight revised words.
// Maintains committed history (past finalized utterances) + replaceable active hypothesis,
// exposing clean O(W) short (3-5 words) and medium (12-20 words) sliding windows.
class IncrementalTranscriptBuffer {
public:
  explicit IncrementalTranscriptBuffer(std::size_t short_window_words = 5U,
                                       std::size_t medium_window_words = 18U,
                                       std::size_t max_committed_words = 32U);

  // Processes a StreamingToken (supports both incremental single-word tokens and full-utterance
  // partial/final snapshots from engines that revise trailing words mid-sentence).
  void ingest(const StreamingToken& token);

  // Updates the current utterance hypothesis directly from text; commits when is_final == true.
  void update_utterance_text(std::string_view utterance_text, bool is_final);

  // Appends a single finalized token directly.
  void append_word(std::string_view word);

  [[nodiscard]] std::string short_window() const;
  [[nodiscard]] std::string medium_window() const;

  void clear();

private:
  [[nodiscard]] std::string tail_words(std::size_t count) const;

  std::size_t short_words_;
  std::size_t medium_words_;
  std::size_t max_committed_;
  std::deque<std::string> committed_;
  std::vector<std::string> active_hypothesis_;
};

} // namespace deckavox::asr
