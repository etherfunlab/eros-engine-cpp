// SPDX-License-Identifier: MIT
// The size the `regex` crate gives a compiled pattern. `Regex::new` fails with `CompiledTooBig`
// when the Thompson NFA that regex-automata 0.4.18 builds, forward or reverse, takes more heap than
// the size limit. The builder counts `states * size_of::<State>()` plus the heap each state holds
// (`thompson/builder.rs`); a pattern is only as big as the states and transitions its compile adds.
// This file repeats that compile over the HIR, counting and building nothing: the same states in
// the same order (`thompson/compiler.rs`, `literal_trie.rs`), the UTF-8 automaton of a class
// through the same caches (`thompson/map.rs`) because the caches hash the ids of the states, and
// the sequences of `regex_syntax::utf8`.

#include "regex_size_internal.hpp"

#include "eros/llm/regex.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::regex {

namespace {

// `size_of::<State>()`, `size_of::<Transition>()` and `size_of::<StateID>()`.
constexpr std::size_t STATE_BYTES = 32;
constexpr std::size_t TRANSITION_BYTES = 8;
constexpr std::size_t STATE_ID_BYTES = 4;

constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;
constexpr std::uint64_t FNV_INIT = 14695981039346656037ULL;

constexpr std::size_t UTF8_CACHE_CAPACITY = 10'000;
constexpr std::size_t SUFFIX_CACHE_CAPACITY = 1'000;

struct ByteRange {
  std::uint8_t start;
  std::uint8_t end;
};

// One UTF-8 sequence of byte ranges, one to four long.
struct Utf8Sequence {
  std::array<ByteRange, 4> ranges{};
  std::size_t length = 0;
};

std::uint32_t max_scalar_value(std::size_t bytes) {
  switch (bytes) {
  case 1:
    return 0x7FU;
  case 2:
    return 0x7FFU;
  case 3:
    return 0xFFFFU;
  default:
    return 0x10FFFFU;
  }
}

// The UTF-8 bytes of `c`, a Unicode scalar value.
std::array<std::uint8_t, 4> encode_utf8(std::uint32_t c, std::size_t& length) {
  std::array<std::uint8_t, 4> out{};
  const auto tail = [c](unsigned shift) {
    return static_cast<std::uint8_t>(0x80U | ((c >> shift) & 0x3FU));
  };
  if (c < 0x80U) {
    length = 1;
    out[0] = static_cast<std::uint8_t>(c);
  } else if (c < 0x800U) {
    length = 2;
    out[0] = static_cast<std::uint8_t>(0xC0U | (c >> 6U));
    out[1] = tail(0);
  } else if (c < 0x10000U) {
    length = 3;
    out[0] = static_cast<std::uint8_t>(0xE0U | (c >> 12U));
    out[1] = tail(6);
    out[2] = tail(0);
  } else {
    length = 4;
    out[0] = static_cast<std::uint8_t>(0xF0U | (c >> 18U));
    out[1] = tail(12);
    out[2] = tail(6);
    out[3] = tail(0);
  }
  return out;
}

// `Utf8Sequences::new(first, last)` collected, in the order the iterator yields them.
std::vector<Utf8Sequence> utf8_sequences(std::uint32_t first, std::uint32_t last) {
  std::vector<Utf8Sequence> sequences;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> stack{{first, last}};
  while (!stack.empty()) {
    auto [start, end] = stack.back();
    stack.pop_back();
    for (;;) {
      if (start < 0xE000U && end > 0xD7FFU) {
        stack.emplace_back(0xE000U, end);
        end = 0xD7FFU;
        continue;
      }
      if (start > end) {
        break;
      }
      bool split = false;
      for (std::size_t i = 1; i < 4 && !split; ++i) {
        const std::uint32_t max = max_scalar_value(i);
        if (start <= max && max < end) {
          stack.emplace_back(max + 1, end);
          end = max;
          split = true;
        }
      }
      if (split) {
        continue;
      }
      if (end <= 0x7FU) {
        Utf8Sequence ascii;
        ascii.length = 1;
        ascii.ranges[0].start = static_cast<std::uint8_t>(start);
        ascii.ranges[0].end = static_cast<std::uint8_t>(end);
        sequences.push_back(ascii);
        break;
      }
      for (unsigned i = 1; i < 4 && !split; ++i) {
        const std::uint32_t m = (std::uint32_t{1} << (6U * i)) - 1U;
        if ((start & ~m) != (end & ~m)) {
          if ((start & m) != 0) {
            stack.emplace_back((start | m) + 1, end);
            end = start | m;
            split = true;
          } else if ((end & m) != m) {
            stack.emplace_back(end & ~m, end);
            end = (end & ~m) - 1;
            split = true;
          }
        }
      }
      if (split) {
        continue;
      }
      std::size_t length = 0;
      const auto from = encode_utf8(start, length);
      const auto to = encode_utf8(end, length);
      Utf8Sequence sequence;
      sequence.length = length;
      for (std::size_t i = 0; i < length; ++i) {
        sequence.ranges[i].start = from[i];
        sequence.ranges[i].end = to[i];
      }
      sequences.push_back(sequence);
      break;
    }
  }
  return sequences;
}

// A transition of a sparse state: its byte range and the id of the state it leads to.
struct Transition {
  std::uint8_t start;
  std::uint8_t end;
  std::uint64_t next;
  bool operator==(const Transition&) const = default;
};

// `Utf8BoundedMap`: a direct-mapped cache of compiled sparse states, cleared by bumping a version.
class BoundedMap {
public:
  void clear() {
    if (map_.empty()) {
      map_.assign(UTF8_CACHE_CAPACITY, Entry{});
    } else {
      ++version_;
      if (version_ == 0) {
        map_.assign(UTF8_CACHE_CAPACITY, Entry{});
      }
    }
  }

  [[nodiscard]] std::size_t hash(std::span<const Transition> key) const {
    std::uint64_t h = FNV_INIT;
    for (const Transition& t : key) {
      h = (h ^ std::uint64_t{t.start}) * FNV_PRIME;
      h = (h ^ std::uint64_t{t.end}) * FNV_PRIME;
      h = (h ^ t.next) * FNV_PRIME;
    }
    return static_cast<std::size_t>(h % map_.size());
  }

  [[nodiscard]] std::optional<std::uint64_t> get(std::span<const Transition> key,
                                                 std::size_t hash) const {
    const Entry& entry = map_[hash];
    if (entry.version != version_ || !std::ranges::equal(entry.key, key)) {
      return std::nullopt;
    }
    return entry.value;
  }

  void set(std::span<const Transition> key, std::size_t hash, std::uint64_t value) {
    map_[hash] = Entry{.version = version_, .key = {key.begin(), key.end()}, .value = value};
  }

private:
  struct Entry {
    std::uint16_t version = 0;
    std::vector<Transition> key;
    std::uint64_t value = 0;
  };

  std::uint16_t version_ = 0;
  std::vector<Entry> map_;
};

struct SuffixKey {
  std::uint64_t from;
  std::uint8_t start;
  std::uint8_t end;
  bool operator==(const SuffixKey&) const = default;
};

// `Utf8SuffixMap`.
class SuffixMap {
public:
  void clear() {
    if (map_.empty()) {
      map_.assign(SUFFIX_CACHE_CAPACITY, Entry{});
    } else {
      ++version_;
      if (version_ == 0) {
        map_.assign(SUFFIX_CACHE_CAPACITY, Entry{});
      }
    }
  }

  [[nodiscard]] std::size_t hash(const SuffixKey& key) const {
    std::uint64_t h = FNV_INIT;
    h = (h ^ key.from) * FNV_PRIME;
    h = (h ^ std::uint64_t{key.start}) * FNV_PRIME;
    h = (h ^ std::uint64_t{key.end}) * FNV_PRIME;
    return static_cast<std::size_t>(h % map_.size());
  }

  [[nodiscard]] std::optional<std::uint64_t> get(const SuffixKey& key, std::size_t hash) const {
    const Entry& entry = map_[hash];
    if (entry.version != version_ || !(key == entry.key)) {
      return std::nullopt;
    }
    return entry.value;
  }

  void set(const SuffixKey& key, std::size_t hash, std::uint64_t value) {
    map_[hash] = Entry{.version = version_, .key = key, .value = value};
  }

private:
  struct Entry {
    std::uint16_t version = 0;
    SuffixKey key{.from = 0, .start = 0, .end = 0};
    std::uint64_t value = 0;
  };

  std::uint16_t version_ = 0;
  std::vector<Entry> map_;
};

// `literal_trie.rs`: the alternation of at least two literals as a trie, in the direction of the
// NFA being built.
class LiteralTrie {
public:
  explicit LiteralTrie(bool reverse) : reverse_{reverse}, states_(1) {}

  void add(std::string_view bytes) {
    std::size_t prev = 0;
    const std::size_t n = bytes.size();
    for (std::size_t i = 0; i < n; ++i) {
      const auto byte = static_cast<std::uint8_t>(bytes[reverse_ ? n - 1 - i : i]);
      prev = get_or_add_state(prev, byte);
    }
    states_[prev].add_match();
  }

  struct Frame {
    std::size_t state;
    std::size_t next_chunk;
    std::size_t position;
    std::size_t chunk_end;
    std::size_t union_length;
    std::size_t sparse_length;
  };

  // The chunks of a state: the closed ones, then the open one.
  [[nodiscard]] std::pair<std::size_t, std::size_t> chunk(std::size_t state,
                                                          std::size_t index) const {
    const State& s = states_[state];
    return index < s.chunks.size() ? s.chunks[index]
                                   : std::pair{s.active_chunk_start(), s.transitions.size()};
  }

  [[nodiscard]] std::size_t chunk_count(std::size_t state) const {
    return states_[state].chunks.size() + 1;
  }

  [[nodiscard]] Frame frame(std::size_t state) const {
    const auto [start, end] = chunk(state, 0);
    return Frame{
        .state = state,
        .next_chunk = 1,
        .position = start,
        .chunk_end = end,
        .union_length = 0,
        .sparse_length = 0,
    };
  }

  [[nodiscard]] bool is_leaf(std::size_t state) const { return states_[state].transitions.empty(); }

  [[nodiscard]] std::size_t next_of(const Frame& f) const {
    return states_[f.state].transitions[f.position].next;
  }

private:
  struct Edge {
    std::uint8_t byte;
    std::size_t next;
  };

  struct State {
    std::vector<Edge> transitions;
    std::vector<std::pair<std::size_t, std::size_t>> chunks;

    [[nodiscard]] std::size_t active_chunk_start() const {
      return chunks.empty() ? 0 : chunks.back().second;
    }

    void add_match() {
      if (transitions.empty() && !chunks.empty()) {
        return;
      }
      chunks.emplace_back(active_chunk_start(), transitions.size());
    }
  };

  std::size_t get_or_add_state(std::size_t from, std::uint8_t byte) {
    State& state = states_[from];
    const std::size_t begin = state.active_chunk_start();
    std::size_t at = begin;
    std::size_t hi = state.transitions.size();
    while (at < hi) {
      const std::size_t mid = at + ((hi - at) / 2);
      if (state.transitions[mid].byte < byte) {
        at = mid + 1;
      } else {
        hi = mid;
      }
    }
    if (at < state.transitions.size() && state.transitions[at].byte == byte) {
      return state.transitions[at].next;
    }
    const std::size_t next = states_.size();
    // `states_` may grow: `state` is not used after the push.
    const std::size_t position = at;
    states_.emplace_back();
    states_[from].transitions.insert(states_[from].transitions.begin() +
                                         static_cast<std::ptrdiff_t>(position),
                                     Edge{.byte = byte, .next = next});
    return next;
  }

  bool reverse_;
  std::vector<State> states_;
};

// Thrown once the count passes the limit, as the builder errors at the first state that does.
struct LimitPassed : std::exception {};

// The NFA builder's accounting, for the forward or the reverse NFA of one pattern.
class Model {
public:
  Model(bool reverse, std::size_t stop_after) : reverse_{reverse}, stop_after_{stop_after} {}

  // The bytes the builder holds when the pattern is compiled, or the count at the first state past
  // `stop_after`.
  std::size_t run(const Hir& hir) {
    try {
      compile(hir);
    } catch (const LimitPassed&) {
      return total();
    }
    return total();
  }

private:
  [[nodiscard]] std::size_t total() const { return (states_ * STATE_BYTES) + memory_; }

  void check() const {
    if (total() > stop_after_) {
      throw LimitPassed{};
    }
  }

  // `Builder::add`: the id of the new state, whose heap is `heap` bytes.
  std::size_t add(std::size_t heap = 0) {
    memory_ += heap;
    const std::size_t id = states_++;
    check();
    return id;
  }

  // `Builder::patch`: a union takes one more alternate.
  void patch(bool from_union) {
    if (from_union) {
      memory_ += STATE_ID_BYTES;
      check();
    }
  }

  // What `compile` of one sub-expression reports: whether its last state is a union, the only
  // state a patch makes bigger.
  using EndsInUnion = bool;

  void compile(const Hir& hir) {
    const Properties& props = hir.properties();
    const bool all_anchored = reverse_ ? props.look_set_suffix.contains(Look::End)
                                       : props.look_set_prefix.contains(Look::Start);
    EndsInUnion prefix_union = false;
    if (all_anchored) {
      add();
    } else {
      // `c_at_least(.any byte, non-greedy, 0)`: a union, the class of all bytes, two patches.
      add();
      add();
      add(TRANSITION_BYTES);
      patch(true);
      prefix_union = true;
    }
    EndsInUnion one = false;
    if (reverse_) {
      one = c(hir);
    } else {
      add();
      const EndsInUnion inner = c(hir);
      add();
      patch(inner);
    }
    add();
    patch(one);
    patch(prefix_union);
  }

  EndsInUnion c(const Hir& hir) {
    return std::visit(
        [this](const auto& kind) -> EndsInUnion {
          using K = std::decay_t<decltype(kind)>;
          if constexpr (std::is_same_v<K, Hir::Empty> || std::is_same_v<K, Look>) {
            add();
            return false;
          } else if constexpr (std::is_same_v<K, Hir::Literal>) {
            return c_literal(kind._0);
          } else if constexpr (std::is_same_v<K, ClassUnicode>) {
            return c_unicode_class(kind);
          } else if constexpr (std::is_same_v<K, Hir::Repetition>) {
            return c_repetition(kind);
          } else if constexpr (std::is_same_v<K, Hir::Capture>) {
            return c_cap(*kind.sub);
          } else if constexpr (std::is_same_v<K, Hir::Concat>) {
            return c_concat(kind._0.size(), [this, &kind](std::size_t i) { return c(kind._0[i]); });
          } else {
            return c_alt(kind._0);
          }
        },
        hir.kind());
  }

  EndsInUnion c_literal(std::string_view bytes) {
    return c_concat(bytes.size(), [this](std::size_t) {
      add();
      return false;
    });
  }

  // `c_concat`: `compile_item(i)` compiles item `i`; a reverse NFA compiles them last to first.
  template <class Item> EndsInUnion c_concat(std::size_t count, Item&& compile_item) {
    if (count == 0) {
      add();
      return false;
    }
    EndsInUnion end = compile_item(reverse_ ? count - 1 : 0);
    for (std::size_t k = 1; k < count; ++k) {
      const EndsInUnion next = compile_item(reverse_ ? count - 1 - k : k);
      patch(end);
      end = next;
    }
    return end;
  }

  EndsInUnion c_exactly(const Hir& sub, std::uint32_t n) {
    return c_concat(n, [this, &sub](std::size_t) { return c(sub); });
  }

  EndsInUnion c_cap(const Hir& sub) {
    if (reverse_) {
      return c(sub);
    }
    add();
    const EndsInUnion inner = c(sub);
    add();
    patch(inner);
    return false;
  }

  EndsInUnion c_repetition(const Hir::Repetition& rep) {
    const Hir& sub = *rep.sub;
    if (rep.min == 0 && rep.max == 1U) {
      // `c_zero_or_one`.
      add();
      const EndsInUnion inner = c(sub);
      add();
      patch(true);
      patch(true);
      patch(inner);
      return false;
    }
    if (!rep.max) {
      return c_at_least(sub, rep.min);
    }
    if (rep.min == *rep.max) {
      return c_exactly(sub, rep.min);
    }
    return c_bounded(sub, rep.min, *rep.max);
  }

  EndsInUnion c_bounded(const Hir& sub, std::uint32_t min, std::uint32_t max) {
    EndsInUnion prev_end = c_exactly(sub, min);
    add();
    for (std::uint32_t i = min; i < max; ++i) {
      add();
      const EndsInUnion compiled = c(sub);
      patch(prev_end);
      patch(true);
      patch(true);
      prev_end = compiled;
    }
    patch(prev_end);
    return false;
  }

  EndsInUnion c_at_least(const Hir& sub, std::uint32_t n) {
    if (n == 0) {
      const std::optional<std::size_t> shortest = sub.properties().minimum_len;
      if (shortest && *shortest > 0) {
        add();
        const EndsInUnion compiled = c(sub);
        patch(true);
        patch(compiled);
        return true;
      }
      const EndsInUnion compiled = c(sub);
      add();
      patch(compiled);
      patch(true);
      add();
      add();
      patch(true);
      patch(true);
      patch(true);
      return false;
    }
    if (n == 1) {
      const EndsInUnion compiled = c(sub);
      add();
      patch(compiled);
      patch(true);
      return true;
    }
    const EndsInUnion prefix = c_exactly(sub, n - 1);
    const EndsInUnion last = c(sub);
    add();
    patch(prefix);
    patch(last);
    patch(true);
    return true;
  }

  EndsInUnion c_alt(const std::vector<Hir>& alternates) {
    const auto literals = static_cast<std::size_t>(std::ranges::count_if(
        alternates, [](const Hir& e) { return std::holds_alternative<Hir::Literal>(e.kind()); }));
    if (literals > 1 && literals == alternates.size()) {
      return c_literal_trie(alternates);
    }
    // `c_alt_iter`: the first two alternates, the union and the end, then the rest.
    const EndsInUnion first = c(alternates[0]);
    const EndsInUnion second = c(alternates[1]);
    add();
    add();
    patch(true);
    patch(first);
    patch(true);
    patch(second);
    for (std::size_t i = 2; i < alternates.size(); ++i) {
      const EndsInUnion compiled = c(alternates[i]);
      patch(true);
      patch(compiled);
    }
    return false;
  }

  EndsInUnion c_literal_trie(const std::vector<Hir>& alternates) {
    LiteralTrie trie{reverse_};
    for (const Hir& alternate : alternates) {
      trie.add(std::get<Hir::Literal>(alternate.kind())._0);
    }
    add();
    std::vector<LiteralTrie::Frame> stack;
    LiteralTrie::Frame f = trie.frame(0);
    for (;;) {
      if (f.position < f.chunk_end) {
        const std::size_t next = trie.next_of(f);
        ++f.position;
        ++f.sparse_length;
        if (!trie.is_leaf(next)) {
          stack.push_back(f);
          f = trie.frame(next);
        }
        continue;
      }
      if (f.sparse_length > 0) {
        add(f.sparse_length == 1 ? 0 : f.sparse_length * TRANSITION_BYTES);
        ++f.union_length;
        f.sparse_length = 0;
      }
      if (f.next_chunk < trie.chunk_count(f.state)) {
        ++f.union_length;
        std::tie(f.position, f.chunk_end) = trie.chunk(f.state, f.next_chunk);
        ++f.next_chunk;
        continue;
      }
      add(f.union_length * STATE_ID_BYTES);
      if (stack.empty()) {
        return false;
      }
      f = stack.back();
      stack.pop_back();
    }
  }

  EndsInUnion c_unicode_class(const ClassUnicode& cls) {
    const std::span<const ClassUnicodeRange> ranges = cls.ranges();
    const bool ascii = ranges.empty() || ranges.back().second <= U'\x7F';
    if (ascii) {
      add();
      add(ranges.size() * TRANSITION_BYTES);
      return false;
    }
    if (reverse_) {
      return c_class_reverse_with_suffix(cls);
    }
    return c_class_forward(cls);
  }

  // The UTF-8 sequences of all the ranges of `cls`, in order; a repetition compiles its class once
  // per copy, so they are made once.
  const std::vector<Utf8Sequence>& sequences_of(const ClassUnicode& cls) {
    auto [at, inserted] = sequences_.try_emplace(&cls);
    if (inserted) {
      for (const auto& [first, last] : cls.ranges()) {
        const std::vector<Utf8Sequence> of_range =
            utf8_sequences(static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(last));
        at->second.insert(at->second.end(), of_range.begin(), of_range.end());
      }
    }
    return at->second;
  }

  // `Utf8Compiler`: Daciuk's algorithm over the sequences, which share prefixes in `uncompiled`
  // and suffixes through the bounded map.
  EndsInUnion c_class_forward(const ClassUnicode& cls) {
    struct Node {
      std::vector<Transition> trans;
      std::optional<ByteRange> last;
    };
    const std::uint64_t target = add();
    bounded_.clear();
    std::vector<Node> uncompiled;
    uncompiled.emplace_back();

    const auto same_range = [](const std::optional<ByteRange>& last, const ByteRange& range) {
      return last.has_value() && last->start == range.start && last->end == range.end;
    };
    const auto set_last_transition = [](Node& node, std::uint64_t next) {
      if (node.last) {
        node.trans.push_back(
            Transition{.start = node.last->start, .end = node.last->end, .next = next});
        node.last.reset();
      }
    };
    const auto compile_node = [&](const std::vector<Transition>& node) -> std::uint64_t {
      const std::size_t hash = bounded_.hash(node);
      if (const auto id = bounded_.get(node, hash)) {
        return *id;
      }
      const std::uint64_t id = add(node.size() * TRANSITION_BYTES);
      bounded_.set(node, hash, id);
      return id;
    };
    const auto compile_from = [&](std::size_t from) {
      std::uint64_t next = target;
      while (from + 1 < uncompiled.size()) {
        Node node = std::move(uncompiled.back());
        uncompiled.pop_back();
        set_last_transition(node, next);
        next = compile_node(node.trans);
      }
      set_last_transition(uncompiled.back(), next);
    };

    for (const Utf8Sequence& sequence : sequences_of(cls)) {
      std::size_t prefix = 0;
      while (prefix < sequence.length && prefix < uncompiled.size() &&
             same_range(uncompiled[prefix].last, sequence.ranges[prefix])) {
        ++prefix;
      }
      compile_from(prefix);
      uncompiled.back().last = sequence.ranges[prefix];
      for (std::size_t i = prefix + 1; i < sequence.length; ++i) {
        uncompiled.push_back(Node{.trans = {}, .last = sequence.ranges[i]});
      }
    }
    compile_from(0);
    compile_node(uncompiled.back().trans);
    return false;
  }

  // `c_unicode_class_reverse_with_suffix`: one chain of byte ranges per sequence, reusing a chain's
  // tail through the suffix map.
  EndsInUnion c_class_reverse_with_suffix(const ClassUnicode& cls) {
    suffix_.clear();
    add();
    const std::uint64_t alt_end = add();
    for (const Utf8Sequence& sequence : sequences_of(cls)) {
      std::uint64_t end = alt_end;
      for (std::size_t i = 0; i < sequence.length; ++i) {
        const ByteRange range = sequence.ranges[i];
        const SuffixKey key{.from = end, .start = range.start, .end = range.end};
        const std::size_t hash = suffix_.hash(key);
        if (const auto id = suffix_.get(key, hash)) {
          end = *id;
          continue;
        }
        end = add();
        suffix_.set(key, hash, end);
      }
      patch(true);
    }
    return false;
  }

  bool reverse_;
  std::size_t stop_after_;
  std::size_t states_ = 0;
  std::size_t memory_ = 0;
  BoundedMap bounded_;
  SuffixMap suffix_;
  std::map<const ClassUnicode*, std::vector<Utf8Sequence>> sequences_;
};

} // namespace

std::size_t nfa_memory_usage(const Hir& hir, std::size_t stop_after) {
  const std::size_t forward = Model{false, stop_after}.run(hir);
  if (forward > stop_after) {
    return forward;
  }
  return std::max(forward, Model{true, stop_after}.run(hir));
}

} // namespace eros::llm::regex
