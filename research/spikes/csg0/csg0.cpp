// CSG-0: a deliberately small byte-exact concrete-syntax template experiment.
// This is research code, not a network format or a browser decoder.

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <brotli/decode.h>
#include <brotli/encode.h>

using Bytes = std::vector<std::uint8_t>;

namespace {

constexpr std::array<std::uint8_t, 4> kMagic{'C', 'S', 'G', '0'};
constexpr std::uint8_t kVersion = 0;
constexpr std::uint8_t kRaw = 0;
constexpr std::uint8_t kCsg = 1;

struct Slot { std::size_t start; std::size_t end; };
struct Occurrence { std::size_t start; std::size_t end; std::vector<Slot> slots; };
struct Template { std::vector<Bytes> parts; std::uint8_t arity = 0; };
struct Candidate { Template value; std::vector<Occurrence> occurrences; std::int64_t score = 0; };
struct PlannedCall { std::size_t candidate; Occurrence occurrence; };
struct PlanItem {
  bool raw = true;
  std::size_t start = 0;
  std::size_t end = 0;
  PlannedCall call{};
};
struct Parsed {
  std::uint8_t mode = 0;
  std::uint64_t original_length = 0;
  std::vector<Template> templates;
  std::uint8_t command_coding = 0;
  std::array<std::uint8_t, 256> code_lengths{};
  std::size_t command_offset = 0;
};
struct Huffman {
  std::array<std::uint8_t, 256> lengths{};
  std::array<std::uint64_t, 256> codes{};
  struct Node { int child[2] = {-1, -1}; int symbol = -1; };
  std::vector<Node> tree;
  std::uint8_t max_length = 0;
};

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

Bytes read_file(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) fail("cannot open input: " + path);
  return Bytes(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void write_file(const std::string& path, const Bytes& data) {
  std::ofstream stream(path, std::ios::binary);
  if (!stream) fail("cannot open output: " + path);
  stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!stream) fail("cannot write output: " + path);
}

void put_varint(Bytes& out, std::uint64_t value) {
  while (value >= 0x80U) {
    out.push_back(static_cast<std::uint8_t>(value) | 0x80U);
    value >>= 7U;
  }
  out.push_back(static_cast<std::uint8_t>(value));
}

std::uint64_t get_varint(const Bytes& input, std::size_t& pos, const char* what) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64; shift += 7) {
    if (pos >= input.size()) fail(std::string("truncated ") + what);
    const std::uint8_t byte = input[pos++];
    if (shift == 63 && (byte & 0xfeU) != 0) fail(std::string("overflowing ") + what);
    value |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
    if ((byte & 0x80U) == 0) return value;
  }
  fail(std::string("overlong ") + what);
}

std::size_t varint_size(std::uint64_t value) {
  std::size_t size = 1;
  while (value >= 0x80U) { value >>= 7U; ++size; }
  return size;
}

void build_huffman_tree(Huffman& code) {
  code.tree.clear(); code.tree.push_back({});
  for (unsigned symbol = 0; symbol < 256; ++symbol) {
    const auto length = code.lengths[symbol];
    if (length == 0) continue;
    int node = 0;
    for (int bit = static_cast<int>(length) - 1; bit >= 0; --bit) {
      const auto direction = static_cast<unsigned>((code.codes[symbol] >> static_cast<unsigned>(bit)) & 1U);
      if (code.tree[static_cast<std::size_t>(node)].symbol >= 0) fail("invalid Huffman code lengths");
      auto child = code.tree[static_cast<std::size_t>(node)].child[direction];
      if (child < 0) { child = static_cast<int>(code.tree.size()); code.tree[static_cast<std::size_t>(node)].child[direction] = child; code.tree.push_back({}); }
      node = child;
    }
    if (code.tree[static_cast<std::size_t>(node)].symbol >= 0 || code.tree[static_cast<std::size_t>(node)].child[0] >= 0 || code.tree[static_cast<std::size_t>(node)].child[1] >= 0) fail("invalid Huffman code lengths");
    code.tree[static_cast<std::size_t>(node)].symbol = static_cast<int>(symbol);
  }
}

Huffman make_huffman(const Bytes& input) {
  struct Node { std::uint64_t frequency; int symbol; int left; int right; };
  struct QueueItem { std::uint64_t frequency; int node; bool operator>(const QueueItem& other) const { return frequency > other.frequency || (frequency == other.frequency && node > other.node); } };
  std::array<std::uint64_t, 256> frequencies{};
  for (const auto byte : input) ++frequencies[byte];
  std::vector<Node> nodes;
  std::priority_queue<QueueItem, std::vector<QueueItem>, std::greater<QueueItem>> queue;
  for (int symbol = 0; symbol < 256; ++symbol) {
    if (frequencies[static_cast<std::size_t>(symbol)] == 0) continue;
    nodes.push_back({frequencies[static_cast<std::size_t>(symbol)], symbol, -1, -1});
    queue.push({frequencies[static_cast<std::size_t>(symbol)], static_cast<int>(nodes.size() - 1)});
  }
  Huffman result;
  if (queue.empty()) return result;
  if (queue.size() == 1) {
    result.lengths[static_cast<std::size_t>(nodes[static_cast<std::size_t>(queue.top().node)].symbol)] = 1;
  } else {
    while (queue.size() > 1) {
      const auto left = queue.top(); queue.pop();
      const auto right = queue.top(); queue.pop();
      nodes.push_back({left.frequency + right.frequency, -1, left.node, right.node});
      queue.push({left.frequency + right.frequency, static_cast<int>(nodes.size() - 1)});
    }
    const auto root = queue.top().node;
    std::vector<std::pair<int, std::uint8_t>> stack{{root, 0}};
    while (!stack.empty()) {
      const auto [node, depth] = stack.back(); stack.pop_back();
      const auto& current = nodes[static_cast<std::size_t>(node)];
      if (current.symbol >= 0) {
        if (depth == 0 || depth > 55) fail("unsupported Huffman code depth");
        result.lengths[static_cast<std::size_t>(current.symbol)] = depth;
      } else {
        stack.push_back({current.left, static_cast<std::uint8_t>(depth + 1)});
        stack.push_back({current.right, static_cast<std::uint8_t>(depth + 1)});
      }
    }
  }
  std::array<std::uint64_t, 56> counts{};
  for (const auto length : result.lengths) { if (length != 0) { ++counts[length]; result.max_length = std::max(result.max_length, length); } }
  std::array<std::uint64_t, 56> next{};
  std::uint64_t code = 0;
  for (unsigned length = 1; length <= result.max_length; ++length) {
    code = (code + counts[length - 1]) << 1U;
    next[length] = code;
  }
  for (unsigned symbol = 0; symbol < 256; ++symbol) {
    const auto length = result.lengths[symbol];
    if (length == 0) continue;
    result.codes[symbol] = next[length]++;
    if (result.codes[symbol] >= (1ULL << length)) fail("invalid Huffman code lengths");
  }
  build_huffman_tree(result);
  return result;
}

Huffman huffman_from_lengths(const std::array<std::uint8_t, 256>& lengths) {
  Huffman result;
  result.lengths = lengths;
  std::array<std::uint64_t, 56> counts{};
  for (const auto length : lengths) {
    if (length > 55) fail("unsupported Huffman code depth");
    if (length != 0) { ++counts[length]; result.max_length = std::max(result.max_length, length); }
  }
  std::array<std::uint64_t, 56> next{};
  std::uint64_t code = 0;
  for (unsigned length = 1; length <= result.max_length; ++length) { code = (code + counts[length - 1]) << 1U; next[length] = code; }
  for (unsigned symbol = 0; symbol < 256; ++symbol) {
    const auto length = lengths[symbol];
    if (length == 0) continue;
    result.codes[symbol] = next[length]++;
    if (result.codes[symbol] >= (1ULL << length)) fail("invalid Huffman code lengths");
  }
  build_huffman_tree(result);
  return result;
}

void put_huffman_bytes(Bytes& out, const Bytes& input, const Huffman& code) {
  std::uint8_t current = 0;
  unsigned used = 0;
  for (const auto symbol : input) {
    const auto length = code.lengths[symbol];
    for (int bit = static_cast<int>(length) - 1; bit >= 0; --bit) {
      current = static_cast<std::uint8_t>((current << 1U) | ((code.codes[symbol] >> static_cast<unsigned>(bit)) & 1U));
      if (++used == 8) { out.push_back(current); current = 0; used = 0; }
    }
  }
  if (used != 0) out.push_back(static_cast<std::uint8_t>(current << (8U - used)));
}

class HuffmanReader {
 public:
  HuffmanReader(const Bytes& input, std::size_t start, std::size_t end, const Huffman& code) : input_(input), pos_(start), end_(end), code_(code) {}
  std::uint8_t next() {
    int node = 0;
    while (code_.tree[static_cast<std::size_t>(node)].symbol < 0) {
      node = code_.tree[static_cast<std::size_t>(node)].child[bit()];
      if (node < 0) fail("invalid Huffman command stream");
    }
    return static_cast<std::uint8_t>(code_.tree[static_cast<std::size_t>(node)].symbol);
  }
  void finish() const {
    if (pos_ != end_ || remaining_bits_ >= 8 || current_ != 0) fail("non-padding bytes after Huffman command stream");
  }
 private:
  std::uint8_t bit() {
    if (remaining_bits_ == 0) {
      if (pos_ >= end_) fail("truncated Huffman command stream");
      current_ = input_[pos_++]; remaining_bits_ = 8;
    }
    const auto value = static_cast<std::uint8_t>((current_ >> (remaining_bits_ - 1U)) & 1U);
    --remaining_bits_;
    if (remaining_bits_ == 0) current_ = 0;
    else current_ &= static_cast<std::uint8_t>((1U << remaining_bits_) - 1U);
    return value;
  }
  const Bytes& input_; std::size_t pos_; std::size_t end_; const Huffman& code_; mutable std::uint8_t current_ = 0; mutable unsigned remaining_bits_ = 0;
};

template <typename Next>
std::uint64_t get_stream_varint(Next& next, const char* what) {
  std::uint64_t value = 0;
  for (unsigned shift = 0; shift < 64; shift += 7) {
    const auto byte = next();
    if (shift == 63 && (byte & 0xfeU) != 0) fail(std::string("overflowing ") + what);
    value |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
    if ((byte & 0x80U) == 0) return value;
  }
  fail(std::string("overlong ") + what);
}

void append(Bytes& out, const Bytes& part) { out.insert(out.end(), part.begin(), part.end()); }
void append(Bytes& out, const Bytes& source, std::size_t start, std::size_t end) {
  out.insert(out.end(), source.begin() + static_cast<std::ptrdiff_t>(start), source.begin() + static_cast<std::ptrdiff_t>(end));
}

std::uint64_t fnv1a(const Bytes& data) {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const auto byte : data) { hash ^= byte; hash *= 1099511628211ULL; }
  return hash;
}

void put_u64(Bytes& out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

std::uint64_t get_u64(const Bytes& input, std::size_t pos) {
  if (input.size() - pos < 8) fail("missing checksum");
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(input[pos + static_cast<std::size_t>(i)]) << (8 * i);
  return value;
}

bool is_space(std::uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool is_name(std::uint8_t c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ':'; }

std::string signature(const Bytes& source, const Occurrence& occurrence) {
  std::string key;
  std::size_t cursor = occurrence.start;
  for (const auto slot : occurrence.slots) {
    key.push_back('F');
    const std::size_t length = slot.start - cursor;
    key.append(reinterpret_cast<const char*>(source.data() + cursor), length);
    key.push_back('\0');
    key.push_back('S');
    cursor = slot.end;
  }
  key.push_back('F');
  key.append(reinterpret_cast<const char*>(source.data() + cursor), occurrence.end - cursor);
  key.push_back('\0');
  return key;
}

Template template_from(const Bytes& source, const Occurrence& occurrence) {
  Template result;
  std::size_t cursor = occurrence.start;
  for (const auto slot : occurrence.slots) {
    result.parts.emplace_back(source.begin() + static_cast<std::ptrdiff_t>(cursor), source.begin() + static_cast<std::ptrdiff_t>(slot.start));
    cursor = slot.end;
  }
  result.parts.emplace_back(source.begin() + static_cast<std::ptrdiff_t>(cursor), source.begin() + static_cast<std::ptrdiff_t>(occurrence.end));
  result.arity = static_cast<std::uint8_t>(occurrence.slots.size());
  return result;
}

std::size_t template_cost(const Template& value) {
  std::size_t total = 1;
  for (const auto& part : value.parts) total += varint_size(part.size()) + part.size();
  return total;
}

std::size_t call_cost(const Occurrence& occurrence, std::size_t id_size = 1) {
  std::size_t total = id_size;
  for (const auto slot : occurrence.slots) {
    const std::size_t length = slot.end - slot.start;
    total += varint_size(length) + length;
  }
  return total;
}

void add_group(std::unordered_map<std::string, std::vector<Occurrence>>& groups, const Bytes& source, const Occurrence& occurrence) {
  if (occurrence.end - occurrence.start < 8 || occurrence.slots.size() > 4) return;
  groups[signature(source, occurrence)].push_back(occurrence);
}

std::vector<Occurrence> html_units(const Bytes& source) {
  std::vector<Occurrence> result;
  for (std::size_t start = 0; start < source.size(); ++start) {
    if (source[start] != '<' || start + 1 >= source.size()) continue;
    std::size_t end = start + 1;
    std::uint8_t quote = 0;
    for (; end < source.size() && end - start <= 2048; ++end) {
      const auto c = source[end];
      if (quote != 0) { if (c == quote) quote = 0; continue; }
      if (c == '\'' || c == '"') { quote = c; continue; }
      if (c == '>') break;
    }
    if (end >= source.size() || source[end] != '>') continue;
    Occurrence exact{start, end + 1, {}};
    result.push_back(exact);
    if (start + 1 >= source.size() || source[start + 1] == '/' || source[start + 1] == '!' || source[start + 1] == '?') {
      start = end;
      continue;
    }
    Occurrence skeleton = exact;
    std::size_t i = start + 1;
    while (i < end && skeleton.slots.size() < 4) {
      if (source[i] != '=') { ++i; continue; }
      ++i;
      while (i < end && is_space(source[i])) ++i;
      if (i >= end) break;
      if (source[i] == '\'' || source[i] == '"') {
        const auto q = source[i++];
        const auto value_start = i;
        while (i < end && source[i] != q) ++i;
        if (i < end && i > value_start) skeleton.slots.push_back({value_start, i});
        if (i < end) ++i;
      } else {
        const auto value_start = i;
        while (i < end && !is_space(source[i]) && source[i] != '>') ++i;
        if (i > value_start) skeleton.slots.push_back({value_start, i});
      }
    }
    if (!skeleton.slots.empty()) result.push_back(std::move(skeleton));
    start = end;
  }
  return result;
}

std::vector<Occurrence> css_units(const Bytes& source) {
  std::vector<Occurrence> result;
  std::size_t start = 0;
  std::size_t parens = 0;
  std::uint8_t quote = 0;
  for (std::size_t i = 0; i < source.size(); ++i) {
    const auto c = source[i];
    if (quote != 0) {
      if (c == '\\' && i + 1 < source.size()) ++i;
      else if (c == quote) quote = 0;
      continue;
    }
    if (c == '\'' || c == '"') { quote = c; continue; }
    if (c == '(') { ++parens; continue; }
    if (c == ')' && parens > 0) { --parens; continue; }
    if (parens != 0) continue;
    if (c == '{') { start = i + 1; continue; }
    if (c != ';' && c != '}') continue;
    if (start < i) {
      std::size_t colon = start;
      while (colon < i && source[colon] != ':') ++colon;
      std::size_t property_start = start;
      while (property_start < colon && is_space(source[property_start])) ++property_start;
      bool valid_property = property_start < colon;
      for (std::size_t p = property_start; p < colon && valid_property; ++p) valid_property = is_name(source[p]) || is_space(source[p]);
      if (colon < i && valid_property) {
        Occurrence exact{start, i + 1, {}};
        result.push_back(exact);
        Occurrence skeleton{start, i + 1, {{colon + 1, i}}};
        result.push_back(std::move(skeleton));
      }
    }
    start = i + 1;
  }
  return result;
}

std::vector<Candidate> discover(const Bytes& source, const std::string& kind, const std::string& template_mode) {
  std::unordered_map<std::string, std::vector<Occurrence>> exact_groups;
  std::unordered_map<std::string, std::vector<Occurrence>> skeleton_groups;
  const auto units = kind == "css" ? css_units(source) : html_units(source);
  std::set<std::pair<std::size_t, std::size_t>> exact_seen;
  for (const auto& unit : units) {
    if ((template_mode == "exact" || template_mode == "both") && exact_seen.insert({unit.start, unit.end}).second) {
      auto exact = unit; exact.slots.clear(); add_group(exact_groups, source, exact);
    }
    if ((template_mode == "skeleton" || template_mode == "both") && !unit.slots.empty()) add_group(skeleton_groups, source, unit);
  }
  std::vector<Candidate> candidates;
  auto materialize = [&](const auto& groups) {
    for (const auto& [_, occurrences] : groups) {
      if (occurrences.size() < 2) continue;
      Candidate candidate{template_from(source, occurrences.front()), occurrences, 0};
      std::int64_t saved = 0;
      for (const auto& occurrence : candidate.occurrences) {
        saved += static_cast<std::int64_t>(occurrence.end - occurrence.start) - static_cast<std::int64_t>(call_cost(occurrence));
      }
      candidate.score = saved - static_cast<std::int64_t>(template_cost(candidate.value)) - 3;
      if (candidate.score > 0) candidates.push_back(std::move(candidate));
    }
  };
  materialize(exact_groups);
  materialize(skeleton_groups);
  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  if (candidates.size() > 255) candidates.resize(255);
  return candidates;
}

std::vector<PlanItem> plan(const Bytes& source, const std::vector<Candidate>& candidates) {
  std::vector<std::vector<PlannedCall>> starts(source.size());
  for (std::size_t index = 0; index < candidates.size(); ++index) {
    for (const auto& occurrence : candidates[index].occurrences) {
      if (occurrence.start < starts.size()) starts[occurrence.start].push_back({index, occurrence});
    }
  }
  std::vector<PlanItem> output;
  std::size_t raw_start = 0;
  for (std::size_t pos = 0; pos < source.size();) {
    std::optional<PlannedCall> best;
    for (const auto& candidate : starts[pos]) {
      if (candidate.occurrence.end > source.size()) continue;
      if (!best || call_cost(candidate.occurrence) < call_cost(best->occurrence) ||
          (call_cost(candidate.occurrence) == call_cost(best->occurrence) && candidate.occurrence.end > best->occurrence.end)) best = candidate;
    }
    if (!best) { ++pos; continue; }
    if (raw_start < pos) output.push_back({true, raw_start, pos, {}});
    output.push_back({false, pos, best->occurrence.end, *best});
    pos = best->occurrence.end;
    raw_start = pos;
  }
  if (raw_start < source.size()) output.push_back({true, raw_start, source.size(), {}});
  return output;
}

Bytes encode_raw(const Bytes& source) {
  Bytes out(kMagic.begin(), kMagic.end());
  out.push_back(kVersion); out.push_back(kRaw); put_varint(out, source.size()); append(out, source); put_u64(out, fnv1a(source));
  return out;
}

Bytes encode_csg(const Bytes& source, const std::string& kind, const std::string& template_mode) {
  auto candidates = template_mode == "none" ? std::vector<Candidate>{} : discover(source, kind, template_mode);
  auto items = plan(source, candidates);
  std::set<std::size_t> used;
  for (const auto& item : items) if (!item.raw) used.insert(item.call.candidate);
  std::vector<std::size_t> old_to_new(candidates.size(), std::numeric_limits<std::size_t>::max());
  std::vector<Template> templates;
  for (const auto old : used) { old_to_new[old] = templates.size(); templates.push_back(candidates[old].value); }

  Bytes commands;
  for (const auto& item : items) {
    if (item.raw) {
      commands.push_back(0); put_varint(commands, item.end - item.start); append(commands, source, item.start, item.end);
      continue;
    }
    const auto id = old_to_new[item.call.candidate];
    if (id == std::numeric_limits<std::size_t>::max()) fail("internal unplanned template");
    put_varint(commands, id + 1);
    for (const auto slot : item.call.occurrence.slots) { put_varint(commands, slot.end - slot.start); append(commands, source, slot.start, slot.end); }
  }
  auto build = [&](bool huffman) {
    Bytes out(kMagic.begin(), kMagic.end());
    out.push_back(kVersion); out.push_back(kCsg); put_varint(out, source.size()); put_varint(out, templates.size());
    for (const auto& value : templates) {
      out.push_back(value.arity);
      for (const auto& part : value.parts) { put_varint(out, part.size()); append(out, part); }
    }
    out.push_back(huffman ? 1 : 0);
    if (huffman) {
      const auto code = make_huffman(commands);
      std::size_t count = 0;
      for (const auto length : code.lengths) if (length != 0) ++count;
      put_varint(out, count);
      for (unsigned symbol = 0; symbol < 256; ++symbol) {
        if (code.lengths[symbol] == 0) continue;
        out.push_back(static_cast<std::uint8_t>(symbol)); out.push_back(code.lengths[symbol]);
      }
      put_huffman_bytes(out, commands, code);
    } else {
      append(out, commands);
    }
    put_u64(out, fnv1a(source));
    return out;
  };
  const auto raw_commands = build(false);
  if (commands.empty()) return raw_commands;
  const auto huffman_commands = build(true);
  return huffman_commands.size() < raw_commands.size() ? huffman_commands : raw_commands;
}

Parsed parse_header(const Bytes& encoded) {
  if (encoded.size() < 6 || !std::equal(kMagic.begin(), kMagic.end(), encoded.begin())) fail("not a CSG-0 stream");
  std::size_t pos = 4;
  if (encoded[pos++] != kVersion) fail("unsupported CSG-0 version");
  Parsed parsed; parsed.mode = encoded[pos++];
  parsed.original_length = get_varint(encoded, pos, "original length");
  if (parsed.mode == kRaw) { parsed.command_offset = pos; return parsed; }
  if (parsed.mode != kCsg) fail("unknown CSG-0 mode");
  const auto count = get_varint(encoded, pos, "template count");
  if (count > 255) fail("template count limit exceeded");
  for (std::uint64_t i = 0; i < count; ++i) {
    if (pos >= encoded.size()) fail("truncated template arity");
    Template value; value.arity = encoded[pos++];
    if (value.arity > 4) fail("template arity limit exceeded");
    for (unsigned part = 0; part <= value.arity; ++part) {
      const auto size = get_varint(encoded, pos, "template part length");
      if (size > encoded.size() - pos) fail("truncated template part");
      value.parts.emplace_back(encoded.begin() + static_cast<std::ptrdiff_t>(pos), encoded.begin() + static_cast<std::ptrdiff_t>(pos + size));
      pos += static_cast<std::size_t>(size);
    }
    parsed.templates.push_back(std::move(value));
  }
  if (pos >= encoded.size()) fail("truncated command coding");
  parsed.command_coding = encoded[pos++];
  if (parsed.command_coding > 1) fail("unknown command coding");
  if (parsed.command_coding == 1) {
    const auto symbols = get_varint(encoded, pos, "Huffman symbol count");
    if (symbols == 0 || symbols > 256) fail("invalid Huffman symbol count");
    for (std::uint64_t i = 0; i < symbols; ++i) {
      if (pos + 2 > encoded.size()) fail("truncated Huffman table");
      const auto symbol = encoded[pos++]; const auto length = encoded[pos++];
      if (length == 0 || length > 55 || parsed.code_lengths[symbol] != 0) fail("invalid Huffman table entry");
      parsed.code_lengths[symbol] = length;
    }
    (void)huffman_from_lengths(parsed.code_lengths);
  }
  parsed.command_offset = pos;
  return parsed;
}

Bytes decode(const Bytes& encoded) {
  const auto parsed = parse_header(encoded);
  std::size_t pos = parsed.command_offset;
  if (encoded.size() < pos + 8) fail("truncated CSG-0 stream");
  const auto command_end = encoded.size() - 8;
  Bytes out;
  if (parsed.original_length > (1ULL << 31U)) fail("output limit exceeded");
  out.reserve(static_cast<std::size_t>(parsed.original_length));
  if (parsed.mode == kRaw) {
    if (command_end - pos != parsed.original_length) fail("raw length mismatch");
    out.insert(out.end(), encoded.begin() + static_cast<std::ptrdiff_t>(pos), encoded.begin() + static_cast<std::ptrdiff_t>(command_end));
    pos = command_end;
  } else {
    auto consume = [&](auto& next) {
      while (out.size() < parsed.original_length) {
      const auto opcode = get_stream_varint(next, "command");
      if (opcode == 0) {
        const auto size = get_stream_varint(next, "raw length");
        if (size > parsed.original_length - out.size()) fail("invalid raw command");
        for (std::uint64_t i = 0; i < size; ++i) out.push_back(next());
        continue;
      }
      const auto id = opcode - 1;
      if (id >= parsed.templates.size()) fail("unknown template ID");
      const auto& value = parsed.templates[static_cast<std::size_t>(id)];
      for (unsigned part = 0; part <= value.arity; ++part) {
        if (value.parts[part].size() > parsed.original_length - out.size()) fail("output limit exceeded");
        append(out, value.parts[part]);
        if (part == value.arity) continue;
        const auto size = get_stream_varint(next, "slot length");
        if (size > parsed.original_length - out.size()) fail("invalid slot command");
        for (std::uint64_t i = 0; i < size; ++i) out.push_back(next());
      }
      }
    };
    if (parsed.command_coding == 0) {
      auto next = [&]() -> std::uint8_t { if (pos >= command_end) fail("truncated command stream"); return encoded[pos++]; };
      consume(next);
      if (pos != command_end) fail("bytes after command stream");
    } else {
      const auto code = huffman_from_lengths(parsed.code_lengths);
      HuffmanReader reader(encoded, pos, command_end, code);
      auto next = [&]() -> std::uint8_t { return reader.next(); };
      consume(next);
      reader.finish();
      pos = command_end;
    }
  }
  if (pos != command_end || out.size() != parsed.original_length) fail("decoded output length mismatch");
  if (fnv1a(out) != get_u64(encoded, command_end)) fail("checksum mismatch");
  return out;
}

struct CommandStats { std::size_t calls = 0; std::size_t raw_commands = 0; std::size_t raw_bytes = 0; };

template <typename Next>
void count_commands(const Parsed& parsed, Next& next, CommandStats& stats) {
  std::uint64_t emitted = 0;
  while (emitted < parsed.original_length) {
    const auto opcode = get_stream_varint(next, "command");
    if (opcode == 0) {
      const auto size = get_stream_varint(next, "raw length");
      if (size > parsed.original_length - emitted) fail("invalid raw command");
      for (std::uint64_t i = 0; i < size; ++i) (void)next();
      emitted += size; ++stats.raw_commands; stats.raw_bytes += static_cast<std::size_t>(size);
      continue;
    }
    const auto id = opcode - 1;
    if (id >= parsed.templates.size()) fail("unknown template ID");
    const auto& value = parsed.templates[static_cast<std::size_t>(id)];
    ++stats.calls;
    for (unsigned part = 0; part <= value.arity; ++part) {
      if (value.parts[part].size() > parsed.original_length - emitted) fail("output limit exceeded");
      emitted += value.parts[part].size();
      if (part == value.arity) continue;
      const auto size = get_stream_varint(next, "slot length");
      if (size > parsed.original_length - emitted) fail("invalid slot command");
      for (std::uint64_t i = 0; i < size; ++i) (void)next();
      emitted += size;
    }
  }
}

std::string infer_kind(const Bytes& source) {
  const std::string_view prefix(reinterpret_cast<const char*>(source.data()), std::min<std::size_t>(source.size(), 512));
  return prefix.find('<') != std::string_view::npos ? "html" : "css";
}

void inspect(const Bytes& encoded) {
  const auto parsed = parse_header(encoded);
  const auto decoded = decode(encoded);
  CommandStats stats;
  if (parsed.mode == kCsg) {
    std::size_t pos = parsed.command_offset;
    const auto end = encoded.size() - 8;
    if (parsed.command_coding == 0) {
      auto next = [&]() -> std::uint8_t { if (pos >= end) fail("truncated command stream"); return encoded[pos++]; };
      count_commands(parsed, next, stats);
      if (pos != end) fail("bytes after command stream");
    } else {
      const auto code = huffman_from_lengths(parsed.code_lengths);
      HuffmanReader reader(encoded, pos, end, code);
      auto next = [&]() -> std::uint8_t { return reader.next(); };
      count_commands(parsed, next, stats);
      reader.finish();
    }
  } else { stats.raw_bytes = decoded.size(); stats.raw_commands = 1; }
  std::cout << "{\"mode\":\"" << (parsed.mode == kCsg ? "csg" : "raw") << "\",\"encoded_bytes\":" << encoded.size()
            << ",\"original_bytes\":" << decoded.size() << ",\"template_count\":" << parsed.templates.size()
            << ",\"calls\":" << stats.calls << ",\"raw_commands\":" << stats.raw_commands << ",\"raw_bytes\":" << stats.raw_bytes << "}\n";
}

void bench(const Bytes& source, const Bytes& csg, unsigned iterations) {
  if (iterations == 0) fail("benchmark iterations must be positive");
  std::size_t compressed_size = BrotliEncoderMaxCompressedSize(source.size());
  Bytes compressed(compressed_size);
  if (BrotliEncoderCompress(5, 22, BROTLI_MODE_TEXT, source.size(), source.data(), &compressed_size, compressed.data()) == BROTLI_FALSE) fail("Brotli benchmark encode failed");
  compressed.resize(compressed_size);
  std::uint64_t sink = 0;
  const auto csg_start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < iterations; ++i) sink ^= fnv1a(decode(csg));
  const auto csg_end = std::chrono::steady_clock::now();
  Bytes output(source.size());
  const auto brotli_start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < iterations; ++i) {
    std::size_t output_size = output.size();
    if (BrotliDecoderDecompress(compressed.size(), compressed.data(), &output_size, output.data()) != BROTLI_DECODER_RESULT_SUCCESS || output_size != source.size()) fail("Brotli benchmark decode failed");
    sink ^= fnv1a(output);
  }
  const auto brotli_end = std::chrono::steady_clock::now();
  const auto csg_seconds = std::chrono::duration<double>(csg_end - csg_start).count();
  const auto brotli_seconds = std::chrono::duration<double>(brotli_end - brotli_start).count();
  const double mib = static_cast<double>(source.size()) * iterations / (1024.0 * 1024.0);
  std::cout << "{\"iterations\":" << iterations << ",\"original_bytes\":" << source.size() << ",\"csg_encoded_bytes\":" << csg.size()
            << ",\"brotli_q5_bytes\":" << compressed.size() << ",\"csg_mib_s\":" << (mib / csg_seconds)
            << ",\"brotli_mib_s\":" << (mib / brotli_seconds) << ",\"sink\":" << sink << "}\n";
}

void usage() {
  std::cerr << "usage:\n  csg0 encode [--kind auto|html|css] [--mode auto|raw|csg] [--templates none|exact|skeleton|both] INPUT OUTPUT\n  csg0 decode INPUT OUTPUT\n  csg0 inspect INPUT\n  csg0 bench INPUT CSG_STREAM [ITERATIONS]\n";
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc < 3) { usage(); return 2; }
    const std::string command = argv[1];
    if (command == "decode") {
      if (argc != 4) { usage(); return 2; }
      write_file(argv[3], decode(read_file(argv[2])));
      return 0;
    }
    if (command == "inspect") {
      if (argc != 3) { usage(); return 2; }
      inspect(read_file(argv[2]));
      return 0;
    }
    if (command == "bench") {
      if (argc != 4 && argc != 5) { usage(); return 2; }
      const unsigned iterations = argc == 5 ? static_cast<unsigned>(std::stoul(argv[4])) : 30U;
      bench(read_file(argv[2]), read_file(argv[3]), iterations);
      return 0;
    }
    if (command != "encode") { usage(); return 2; }
    std::string kind = "auto", mode = "auto", template_mode = "both";
    int arg = 2;
    while (arg < argc && std::string_view(argv[arg]).starts_with("--")) {
      const std::string option = argv[arg++];
      if (arg >= argc) fail("missing value for " + option);
      const std::string value = argv[arg++];
      if (option == "--kind") kind = value;
      else if (option == "--mode") mode = value;
      else if (option == "--templates") template_mode = value;
      else fail("unknown option: " + option);
    }
    if (argc - arg != 2 || (kind != "auto" && kind != "html" && kind != "css") || (mode != "auto" && mode != "raw" && mode != "csg") ||
        (template_mode != "none" && template_mode != "exact" && template_mode != "skeleton" && template_mode != "both")) { usage(); return 2; }
    const auto source = read_file(argv[arg]);
    if (kind == "auto") kind = infer_kind(source);
    const auto raw = encode_raw(source);
    const auto csg = encode_csg(source, kind, template_mode);
    const auto& chosen = mode == "raw" || (mode == "auto" && raw.size() <= csg.size()) ? raw : csg;
    write_file(argv[arg + 1], chosen);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "csg0: " << error.what() << "\n";
    return 1;
  }
}
