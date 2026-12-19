#include "cueframe/asr/transcript_buffer.hpp"

#include <sstream>

namespace cueframe::asr {

namespace {

std::vector<std::string> tokenize_whitespace(std::string_view text) {
  std::vector<std::string> out;
  std::istringstream iss{std::string(text)};
  std::string w;
  while (iss >> w) {
    out.push_back(std::move(w));
  }
  return out;
}

} // namespace

IncrementalTranscriptBuffer::IncrementalTranscriptBuffer(std::size_t short_window_words,
                                                         std::size_t medium_window_words,
                                                         std::size_t max_committed_words)
    : short_words_(short_window_words),
      medium_words_(medium_window_words),
      max_committed_(max_committed_words) {}

void IncrementalTranscriptBuffer::ingest(const StreamingToken& token) {
  if (token.is_full_utterance_snapshot) {
    update_utterance_text(token.text, token.is_stable);
  } else {
    for (const std::string& w : tokenize_whitespace(token.text)) {
      append_word(w);
    }
  }
}

void IncrementalTranscriptBuffer::update_utterance_text(std::string_view utterance_text,
                                                        bool is_final) {
  std::vector<std::string> words = tokenize_whitespace(utterance_text);
  if (is_final) {
    for (std::string& w : words) {
      committed_.push_back(std::move(w));
      while (committed_.size() > max_committed_) {
        committed_.pop_front();
      }
    }
    active_hypothesis_.clear();
  } else {
    active_hypothesis_ = std::move(words);
  }
}

void IncrementalTranscriptBuffer::append_word(std::string_view word) {
  if (word.empty()) {
    return;
  }
  committed_.emplace_back(word);
  while (committed_.size() > max_committed_) {
    committed_.pop_front();
  }
}

std::string IncrementalTranscriptBuffer::short_window() const { return tail_words(short_words_); }

std::string IncrementalTranscriptBuffer::medium_window() const { return tail_words(medium_words_); }

void IncrementalTranscriptBuffer::clear() {
  committed_.clear();
  active_hypothesis_.clear();
}

std::string IncrementalTranscriptBuffer::tail_words(std::size_t count) const {
  const std::size_t total = committed_.size() + active_hypothesis_.size();
  if (total == 0U || count == 0U) {
    return {};
  }

  const std::size_t start_idx = (total > count) ? (total - count) : 0U;
  std::string out;
  for (std::size_t idx = start_idx; idx < total; ++idx) {
    if (!out.empty()) {
      out.push_back(' ');
    }
    if (idx < committed_.size()) {
      out += committed_[idx];
    } else {
      out += active_hypothesis_[idx - committed_.size()];
    }
  }
  return out;
}

} // namespace cueframe::asr
