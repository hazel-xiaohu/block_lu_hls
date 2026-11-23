#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMissing = std::numeric_limits<uint32_t>::max();
constexpr uint64_t kDefaultLineBytes = 64;
constexpr uint64_t kRecordBytes = 8;  // FP32 value + uint32 index.
constexpr uint64_t kOperationLanes = 16;
constexpr uint64_t kTaskBytes = 32;
constexpr uint64_t kDependencyBytes = 8;

struct Coord { uint32_t row, col; };
struct Entry { uint32_t index, line; };
struct Range { uint32_t begin = 0, end = 0; };
struct Contribution { uint32_t k, u_pos, u_line; Range l; };
struct UpperRef { uint32_t k = 0, u_pos = 0; };
struct LowerRef { uint32_t k = 0, l_pos = 0; };
struct SegmentTask {
  uint32_t j = 0, segment = 0;
  std::vector<Contribution> contributions;
  Range divisions;
  std::vector<uint32_t> footprint_lines;
};

struct Pattern {
  uint32_t n = 0, block_size = 0, segment_height = 0, block_count = 0;
  uint32_t line_bytes = kDefaultLineBytes;
  uint64_t local_budget_bytes = 0;  // zero preserves the legacy unbounded-local replay
  uint32_t total_lines = 0, target_block_count = 0;
  uint64_t input_records = 0, macs = 0, divisions = 0, events = 0;
  uint64_t operation_tasks = 0, operation_dependencies = 0;
  uint64_t segment_tasks = 0, segment_dependencies = 0;
  uint64_t block_tasks = 0, block_dependencies = 0;
  std::vector<std::vector<Entry>> lower;  // L(i,k), indexed by k.
  std::vector<std::vector<Entry>> upper;  // U(k,j), indexed by k.
  std::vector<std::vector<LowerRef>> lower_by_row;  // L(i,k), indexed by i.
  std::vector<std::vector<UpperRef>> upper_by_column;  // U(k,j), indexed by j.
  std::vector<uint32_t> diagonal_line;
  std::vector<uint64_t> mac_base, div_base;
  std::vector<int32_t> target_block_slot;
  std::vector<uint32_t> target_line_table;
  std::vector<SegmentTask> segment_schedule;
  std::vector<std::vector<uint32_t>> lower_panels, upper_panels;
};

enum class AccessKind : uint8_t { LSource = 0, USource = 1, Diagonal = 2, MacTarget = 3, DivTarget = 4 };
constexpr size_t kAccessKinds = 5;
const std::array<const char *, kAccessKinds> kAccessNames = {
    "l_source", "u_source", "diagonal", "mac_target", "division_target"};

struct CacheStats {
  std::array<uint64_t, kAccessKinds> misses{};
  uint64_t writebacks = 0, evictions = 0;
  uint64_t reads() const {
    uint64_t value = 0;
    for (uint64_t item : misses) value += item;
    return value;
  }
};

struct MethodStats {
  std::string method;
  uint64_t tasks = 0, dependencies = 0, metadata_bytes = 0;
  uint64_t macs = 0, divisions = 0, unique_events = 0, duplicate_events = 0;
  uint64_t hash_sum = 0, hash_xor = 0, hash_sum2 = 0;
  uint64_t unique_read_lines = 0, unique_write_lines = 0;
  uint64_t read_hash = 0, write_hash = 0;
  double seconds = 0.0;
};

struct HierarchyStats {
  CacheStats ddr;
  uint64_t shared_to_local = 0, local_to_shared = 0;
  uint64_t local_read_records = 0, local_write_records = 0;
  uint64_t peak_local_lines = 0, split_tasks = 0, staging_tasks = 0;
  uint64_t input_batches = 0, output_batches = 0;
  uint64_t local_chunks = 0, local_capacity_flushes = 0, local_split_tasks = 0;
};
struct CacheResult { uint64_t capacity_bytes; CacheStats stats; HierarchyStats hierarchy; };
using SimulationResult = std::pair<MethodStats, std::vector<CacheResult>>;

uint64_t ceil_div(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
uint64_t splitmix64(uint64_t x) {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
}

class ExactLru {
 public:
  ExactLru(uint32_t total_lines, uint32_t capacity_lines)
      : capacity_(capacity_lines), prev_(total_lines, -1), next_(total_lines, -1), flags_(total_lines, 0) {
    if (capacity_ == 0) throw std::runtime_error("cache capacity must contain at least one line");
  }
  // fetch=false installs a complete line returned by local memory. Its old
  // DDR contents are unnecessary; eviction still commits a dirty victim.
  inline void touch(uint32_t line, AccessKind kind, bool write, bool fetch = true) {
    uint8_t &flag = flags_[line];
    if (flag & 1U) {
      if (line != static_cast<uint32_t>(head_)) {
        int32_t p = prev_[line], n = next_[line];
        if (p >= 0) next_[p] = n;
        if (n >= 0) prev_[n] = p;
        if (tail_ == static_cast<int32_t>(line)) tail_ = p;
        prev_[line] = -1; next_[line] = head_;
        if (head_ >= 0) prev_[head_] = static_cast<int32_t>(line);
        head_ = static_cast<int32_t>(line);
      }
      if (write) flag |= 2U;
      return;
    }
    if (fetch) ++stats_.misses[static_cast<size_t>(kind)];
    if (size_ == capacity_) {
      ++stats_.evictions;
      uint32_t victim = static_cast<uint32_t>(tail_);
      int32_t new_tail = prev_[victim];
      if (flags_[victim] & 2U) ++stats_.writebacks;
      flags_[victim] = 0; prev_[victim] = next_[victim] = -1;
      tail_ = new_tail;
      if (tail_ >= 0) next_[tail_] = -1;
      --size_;
      if (size_ == 0) head_ = -1;
    }
    flag = static_cast<uint8_t>(1U | (write ? 2U : 0U));
    prev_[line] = -1; next_[line] = head_;
    if (head_ >= 0) prev_[head_] = static_cast<int32_t>(line);
    head_ = static_cast<int32_t>(line);
    if (tail_ < 0) tail_ = static_cast<int32_t>(line);
    ++size_;
  }
  void flush() {
    for (int32_t line = head_; line >= 0; line = next_[line]) {
      if (flags_[line] & 2U) { ++stats_.writebacks; flags_[line] &= ~2U; }
    }
  }
  const CacheStats &stats() const { return stats_; }
  bool contains(uint32_t line) const { return (flags_[line] & 1U) != 0; }
  void mark_dirty(uint32_t line) {
    if (!contains(line)) throw std::runtime_error("local return to nonresident shared line");
    flags_[line] |= 2U;
  }

 private:
  uint32_t capacity_, size_ = 0;
  int32_t head_ = -1, tail_ = -1;
  std::vector<int32_t> prev_, next_;
  std::vector<uint8_t> flags_;
  CacheStats stats_;
};

class StreamSimulator {
 public:
  StreamSimulator(const Pattern &p, const std::vector<uint64_t> &capacities, bool operation = false)
      : pattern_(p), seen_(p.total_lines, 0), event_seen_((p.events + 63) / 64, 0),
        local_flags_(p.total_lines, 0), local_kind_(p.total_lines), operation_(operation) {
    for (uint64_t bytes : capacities) {
      if (bytes % p.line_bytes) throw std::runtime_error("capacity is not cache-line aligned");
      capacities_.push_back(bytes);
      if (bytes <= p.local_budget_bytes) throw std::runtime_error("total capacity must exceed local budget");
      shared_capacities_.push_back(bytes - p.local_budget_bytes);
      caches_.emplace_back(p.total_lines, static_cast<uint32_t>(bytes / p.line_bytes));
      shared_.emplace_back(p.total_lines, static_cast<uint32_t>((bytes - p.local_budget_bytes) / p.line_bytes));
      hierarchy_.emplace_back();
    }
  }
  inline void access(uint32_t line, AccessKind kind, bool write = false) {
    if (line >= pattern_.total_lines) throw std::runtime_error("line id out of range");
    task_active_ = true;
    for (auto &cache : caches_) cache.touch(line, kind, write);
    if (!local_flags_[line]) { local_lines_.push_back(line); local_kind_[line] = kind; }
    local_flags_[line] |= static_cast<uint8_t>(1U | (write ? 2U : 0U));
    ++local_reads_;
    if (write) ++local_writes_;  // all writes here are read-modify-write targets
    seen_[line] |= static_cast<uint8_t>(1U | (write ? 2U : 0U));
  }
  void prepare_event(bool division) {
    if (!operation_) return;
    if (bundle_events_ == kOperationLanes || (bundle_events_ && division != bundle_division_))
      end_task();
    bundle_division_ = division;
    ++bundle_events_;
  }
  void end_task() {
    flush_local_chunk();
    if (task_active_) for (auto &h : hierarchy_) {
      ++h.staging_tasks;
      if (task_local_split_) ++h.local_split_tasks;
    }
    task_active_ = task_local_split_ = false;
    bundle_events_ = 0;
  }
  void prepare_operands(uint32_t a, uint32_t b, uint32_t c = kMissing) {
    if (!pattern_.local_budget_bytes) return;
    uint64_t missing = !local_flags_[a];
    if (b != a && !local_flags_[b]) ++missing;
    if (c != kMissing && c != a && c != b && !local_flags_[c]) ++missing;
    if (local_lines_.size() + missing > pattern_.local_budget_bytes / pattern_.line_bytes) {
      // Finish a consecutive event prefix before starting the next event.
      // All operands of each MAC/division remain together in one local chunk.
      flush_local_chunk();
      task_local_split_ = true;
      for (auto &h : hierarchy_) ++h.local_capacity_flushes;
    }
  }
  void flush_local_chunk() {
    if (local_lines_.empty()) return;
    std::sort(local_lines_.begin(), local_lines_.end());
    std::vector<uint32_t> dirty_lines;
    for (uint32_t line : local_lines_) if (local_flags_[line] & 2U) dirty_lines.push_back(line);
    for (size_t ci = 0; ci < shared_.size(); ++ci) {
      auto &h = hierarchy_[ci]; auto &shared = shared_[ci];
      const size_t batch_lines = shared_capacities_[ci] / pattern_.line_bytes;
      ++h.local_chunks;
      h.peak_local_lines = std::max<uint64_t>(h.peak_local_lines, local_lines_.size());
      if (local_lines_.size() > batch_lines) ++h.split_tasks;
      // Each input batch fits shared; copy it to the task-local scratchpad
      // before allowing a subsequent batch to replace shared contents.
      for (size_t begin = 0; begin < local_lines_.size(); begin += batch_lines) {
        const size_t end = std::min(local_lines_.size(), begin + batch_lines);
        ++h.input_batches;
        for (size_t i = begin; i < end; ++i) {
          uint32_t line = local_lines_[i];
          if (shared.contains(line)) shared.touch(line, local_kind_[line], false);
        }
        for (size_t i = begin; i < end; ++i) {
          uint32_t line = local_lines_[i];
          shared.touch(line, local_kind_[line], false);
        }
      }
      h.shared_to_local += local_lines_.size();
      h.local_read_records += local_reads_; h.local_write_records += local_writes_;
      // Return full dirty lines after computation. Missing shared copies are
      // reinstalled without read-for-ownership; local holds all unchanged bytes.
      for (size_t begin = 0; begin < dirty_lines.size(); begin += batch_lines) {
        const size_t end = std::min(dirty_lines.size(), begin + batch_lines);
        ++h.output_batches;
        for (size_t i = begin; i < end; ++i) {
          uint32_t line = dirty_lines[i];
          if (shared.contains(line)) shared.touch(line, local_kind_[line], false);
        }
        for (size_t i = begin; i < end; ++i) {
          uint32_t line = dirty_lines[i];
          shared.touch(line, local_kind_[line], true, false);
        }
      }
      h.local_to_shared += dirty_lines.size();
    }
    for (uint32_t line : local_lines_) local_flags_[line] = 0;
    local_lines_.clear(); local_reads_ = local_writes_ = 0;
  }
  inline void mark(uint64_t event, uint64_t tuple_hash) {
    if (event >= pattern_.events) throw std::runtime_error("event id out of range");
    uint64_t &word = event_seen_[event >> 6];
    uint64_t mask = 1ULL << (event & 63U);
    if (word & mask) ++duplicate_events_;
    else { word |= mask; ++unique_events_; }
    hash_sum_ += tuple_hash; hash_xor_ ^= tuple_hash; hash_sum2_ += tuple_hash * tuple_hash;
  }
  uint64_t cached_footprint_lines(const std::vector<uint32_t> &lines) const {
    if (caches_.size() != 1)
      throw std::runtime_error("cache-aware scheduling requires one capacity per replay");
    uint64_t hits = 0;
    for (uint32_t line : lines) hits += caches_[0].contains(line) ? 1U : 0U;
    return hits;
  }
  void finish(MethodStats &method, std::vector<CacheResult> &results) {
    end_task();
    for (auto &cache : caches_) cache.flush();
    for (auto &shared : shared_) shared.flush();
    for (uint32_t line = 0; line < seen_.size(); ++line) {
      if (seen_[line] & 1U) { ++method.unique_read_lines; method.read_hash ^= splitmix64(line); }
      if (seen_[line] & 2U) { ++method.unique_write_lines; method.write_hash ^= splitmix64(line); }
    }
    for (size_t i = 0; i < caches_.size(); ++i) {
      hierarchy_[i].ddr = shared_[i].stats();
      results.push_back(CacheResult{capacities_[i], caches_[i].stats(), hierarchy_[i]});
    }
    method.unique_events = unique_events_; method.duplicate_events = duplicate_events_;
    method.hash_sum = hash_sum_; method.hash_xor = hash_xor_; method.hash_sum2 = hash_sum2_;
    if (unique_events_ != pattern_.events || duplicate_events_) {
      std::ostringstream out;
      out << "event coverage failed unique=" << unique_events_ << " duplicate=" << duplicate_events_
          << " expected=" << pattern_.events;
      throw std::runtime_error(out.str());
    }
  }

 private:
  const Pattern &pattern_;
  std::vector<uint64_t> capacities_;
  std::vector<uint64_t> shared_capacities_;
  std::vector<ExactLru> caches_;
  std::vector<uint8_t> seen_;
  std::vector<uint64_t> event_seen_;
  std::vector<ExactLru> shared_;
  std::vector<HierarchyStats> hierarchy_;
  std::vector<uint8_t> local_flags_;
  std::vector<AccessKind> local_kind_;
  std::vector<uint32_t> local_lines_;
  bool operation_ = false, bundle_division_ = false;
  bool task_active_ = false, task_local_split_ = false;
  uint64_t bundle_events_ = 0, local_reads_ = 0, local_writes_ = 0;
  uint64_t unique_events_ = 0, duplicate_events_ = 0;
  uint64_t hash_sum_ = 0, hash_xor_ = 0, hash_sum2_ = 0;
};

std::mutex g_log_mutex;
void log_progress(const std::string &method, uint32_t major, uint32_t total) {
  if (major % 4096 != 0 && major + 1 != total) return;
  std::lock_guard<std::mutex> lock(g_log_mutex);
  std::cerr << "PB_FULL_LU_INPLACE_PROGRESS method=" << method << " major=" << major << '/' << total << '\n';
}

std::vector<Coord> read_matrix_market(const std::string &path, uint32_t &n) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::string line;
  if (!std::getline(in, line)) throw std::runtime_error("missing MatrixMarket banner");
  std::istringstream banner(line);
  std::string mm, object, format, field, symmetry;
  banner >> mm >> object >> format >> field >> symmetry;
  if (mm != "%%MatrixMarket" || object != "matrix" || format != "coordinate")
    throw std::runtime_error("only MatrixMarket coordinate matrices are supported");
  do { if (!std::getline(in, line)) throw std::runtime_error("missing size line"); }
  while (!line.empty() && line[0] == '%');
  std::istringstream dims(line);
  uint32_t rows = 0, cols = 0; uint64_t declared = 0;
  dims >> rows >> cols >> declared;
  if (!dims || rows != cols) throw std::runtime_error("matrix must be square");
  n = rows;
  std::vector<Coord> coords; coords.reserve(declared * 2);
  uint32_t row = 0, col = 0; uint64_t parsed = 0;
  while (in >> row >> col) {
    std::getline(in, line); ++parsed;
    if (!row || !col || row > n || col > n) throw std::runtime_error("invalid coordinate");
    --row; --col; coords.push_back({row, col});
    if (symmetry != "general" && row != col) coords.push_back({col, row});
  }
  if (parsed != declared) throw std::runtime_error("MatrixMarket record count mismatch");
  std::sort(coords.begin(), coords.end(), [](const Coord &a, const Coord &b) {
    return std::tie(a.col, a.row) < std::tie(b.col, b.row);
  });
  coords.erase(std::unique(coords.begin(), coords.end(), [](const Coord &a, const Coord &b) {
    return a.row == b.row && a.col == b.col;
  }), coords.end());
  return coords;
}

Range block_range(const std::vector<Entry> &entries, uint32_t block, uint32_t block_size) {
  uint32_t lo = block * block_size;
  uint32_t hi = lo + block_size;
  auto begin = std::lower_bound(entries.begin(), entries.end(), lo,
                                [](const Entry &e, uint32_t value) { return e.index < value; });
  auto end = std::lower_bound(begin, entries.end(), hi,
                              [](const Entry &e, uint32_t value) { return e.index < value; });
  return {static_cast<uint32_t>(begin - entries.begin()), static_cast<uint32_t>(end - entries.begin())};
}

uint32_t target_line(const Pattern &p, uint32_t row, uint32_t col) {
  uint32_t ib = row / p.block_size, jb = col / p.block_size;
  int32_t slot = p.target_block_slot[static_cast<size_t>(ib) * p.block_count + jb];
  if (slot < 0) throw std::runtime_error("factor target block missing");
  uint64_t offset = (static_cast<uint64_t>(slot) * p.block_size + row % p.block_size) *
                        p.block_size + col % p.block_size;
  uint32_t line = p.target_line_table[offset];
  if (line == kMissing) {
    std::ostringstream out; out << "symbolic factor target missing (" << row << ',' << col << ')';
    throw std::runtime_error(out.str());
  }
  return line;
}

Pattern build_pattern(const std::string &path, uint32_t block_size, uint32_t segment_height,
                      uint32_t line_bytes) {
  Pattern p; p.block_size = block_size; p.segment_height = segment_height;
  p.line_bytes = line_bytes;
  std::vector<Coord> coords = read_matrix_market(path, p.n);
  p.block_count = static_cast<uint32_t>(ceil_div(p.n, block_size));
  p.lower.resize(p.n); p.upper.resize(p.n); p.diagonal_line.assign(p.n, kMissing);
  p.target_block_slot.assign(static_cast<size_t>(p.block_count) * p.block_count, -1);
  std::vector<uint8_t> present_diag(p.n, 0);
  uint64_t ordinal = 0;
  for (const Coord &coord : coords) {
    uint32_t line = static_cast<uint32_t>((ordinal++ * kRecordBytes) / p.line_bytes);
    if (coord.row > coord.col) p.lower[coord.col].push_back({coord.row, line});
    else if (coord.row < coord.col) p.upper[coord.row].push_back({coord.col, line});
    else { p.diagonal_line[coord.row] = line; present_diag[coord.row] = 1; }
    size_t key = static_cast<size_t>(coord.row / block_size) * p.block_count + coord.col / block_size;
    if (p.target_block_slot[key] < 0) p.target_block_slot[key] = -2;
  }
  // PanguLU's symbolic contract contains explicit diagonal positions.  Add a
  // virtual zero-valued diagonal record only when an external test input lacks one.
  for (uint32_t k = 0; k < p.n; ++k) {
    if (!present_diag[k]) {
      p.diagonal_line[k] = static_cast<uint32_t>((ordinal++ * kRecordBytes) / p.line_bytes);
      size_t key = static_cast<size_t>(k / block_size) * p.block_count + k / block_size;
      if (p.target_block_slot[key] < 0) p.target_block_slot[key] = -2;
    }
  }
  p.input_records = ordinal;
  p.total_lines = static_cast<uint32_t>(ceil_div(ordinal * kRecordBytes, p.line_bytes));
  for (auto &row : p.upper)
    std::sort(row.begin(), row.end(), [](const Entry &a, const Entry &b) { return a.index < b.index; });
  p.lower_by_row.resize(p.n);
  for (uint32_t k = 0; k < p.n; ++k)
    for (uint32_t lpos = 0; lpos < p.lower[k].size(); ++lpos)
      p.lower_by_row[p.lower[k][lpos].index].push_back(LowerRef{k, lpos});
  p.upper_by_column.resize(p.n);
  for (uint32_t k = 0; k < p.n; ++k)
    for (uint32_t upos = 0; upos < p.upper[k].size(); ++upos)
      p.upper_by_column[p.upper[k][upos].index].push_back(UpperRef{k, upos});

  for (int32_t &slot : p.target_block_slot) if (slot == -2) slot = static_cast<int32_t>(p.target_block_count++);
  uint64_t table_size = static_cast<uint64_t>(p.target_block_count) * block_size * block_size;
  if (table_size > std::numeric_limits<size_t>::max()) throw std::runtime_error("target table too large");
  p.target_line_table.assign(static_cast<size_t>(table_size), kMissing);
  auto install = [&](uint32_t row, uint32_t col, uint32_t line) {
    int32_t slot = p.target_block_slot[static_cast<size_t>(row / block_size) * p.block_count + col / block_size];
    uint64_t offset = (static_cast<uint64_t>(slot) * block_size + row % block_size) * block_size + col % block_size;
    p.target_line_table[offset] = line;
  };
  for (uint32_t k = 0; k < p.n; ++k) {
    install(k, k, p.diagonal_line[k]);
    for (const Entry &e : p.lower[k]) install(e.index, k, e.line);
    for (const Entry &e : p.upper[k]) install(k, e.index, e.line);
  }

  p.mac_base.resize(static_cast<size_t>(p.n) + 1, 0);
  p.div_base.resize(static_cast<size_t>(p.n) + 1, 0);
  for (uint32_t k = 0; k < p.n; ++k) {
    p.mac_base[k] = p.macs;
    p.macs += static_cast<uint64_t>(p.lower[k].size()) * p.upper[k].size();
  }
  p.mac_base[p.n] = p.macs;
  for (uint32_t k = 0; k < p.n; ++k) {
    p.div_base[k] = p.macs + p.divisions;
    p.divisions += p.lower[k].size();
  }
  p.div_base[p.n] = p.macs + p.divisions; p.events = p.macs + p.divisions;
  p.operation_tasks = ceil_div(p.macs, kOperationLanes) + ceil_div(p.divisions, kOperationLanes);
  p.operation_dependencies = p.operation_tasks;

  std::map<std::pair<uint32_t, uint32_t>, SegmentTask> segment_map;
  std::set<std::pair<uint32_t, uint32_t>> mac_task_keys, div_task_keys;
  uint64_t mac_contributions = 0;
  for (uint32_t k = 0; k < p.n; ++k) {
    const auto &ls = p.lower[k];
    size_t begin = 0;
    while (begin < ls.size()) {
      uint32_t segment = ls[begin].index / segment_height;
      size_t end = begin + 1;
      while (end < ls.size() && ls[end].index / segment_height == segment) ++end;
      auto &div_task = segment_map[{k, segment}];
      div_task.j = k; div_task.segment = segment;
      div_task.divisions = {static_cast<uint32_t>(begin), static_cast<uint32_t>(end)};
      div_task_keys.insert({k, segment});
      for (uint32_t upos = 0; upos < p.upper[k].size(); ++upos) {
        const Entry &u = p.upper[k][upos];
        auto &task = segment_map[{u.index, segment}];
        task.j = u.index; task.segment = segment;
        task.contributions.push_back({k, upos, u.line,
                                      {static_cast<uint32_t>(begin), static_cast<uint32_t>(end)}});
        mac_task_keys.insert({u.index, segment}); ++mac_contributions;
      }
      begin = end;
    }
  }
  for (auto &item : segment_map) p.segment_schedule.push_back(std::move(item.second));
  p.segment_tasks = mac_task_keys.size() + div_task_keys.size();
  p.segment_dependencies = mac_contributions + p.divisions;

  // Exact cache-line footprints are used only to rank already-legal ready
  // segment tasks.  A stamp table deduplicates L/U/target/diagonal lines per
  // task without changing the arithmetic event stream.
  std::vector<uint32_t> footprint_stamp(p.total_lines, 0);
  uint32_t footprint_token = 0;
  for (SegmentTask &task : p.segment_schedule) {
    if (++footprint_token == 0) {
      std::fill(footprint_stamp.begin(), footprint_stamp.end(), 0);
      footprint_token = 1;
    }
    auto add_line = [&](uint32_t line) {
      if (footprint_stamp[line] != footprint_token) {
        footprint_stamp[line] = footprint_token;
        task.footprint_lines.push_back(line);
      }
    };
    for (const Contribution &c : task.contributions) {
      add_line(c.u_line);
      for (uint32_t li = c.l.begin; li < c.l.end; ++li) {
        const Entry &l = p.lower[c.k][li];
        add_line(l.line);
        add_line(target_line(p, l.index, task.j));
      }
    }
    if (task.divisions.end > task.divisions.begin) {
      add_line(p.diagonal_line[task.j]);
      for (uint32_t li = task.divisions.begin; li < task.divisions.end; ++li)
        add_line(p.lower[task.j][li].line);
    }
  }

  p.lower_panels.resize(p.block_count); p.upper_panels.resize(p.block_count);
  std::vector<std::set<uint32_t>> lower_sets(p.block_count), upper_sets(p.block_count);
  for (uint32_t k = 0; k < p.n; ++k) {
    uint32_t kb = k / block_size;
    for (const Entry &e : p.lower[k]) if (e.index / block_size > kb) lower_sets[kb].insert(e.index / block_size);
    for (const Entry &e : p.upper[k]) if (e.index / block_size > kb) upper_sets[kb].insert(e.index / block_size);
  }
  std::vector<uint8_t> has_last(static_cast<size_t>(p.block_count) * p.block_count, 0);
  for (uint32_t kb = 0; kb < p.block_count; ++kb) {
    p.lower_panels[kb].assign(lower_sets[kb].begin(), lower_sets[kb].end());
    p.upper_panels[kb].assign(upper_sets[kb].begin(), upper_sets[kb].end());
    ++p.block_tasks;
    size_t diag_key = static_cast<size_t>(kb) * p.block_count + kb;
    if (has_last[diag_key]) ++p.block_dependencies;
    for (uint32_t jb : p.upper_panels[kb]) {
      ++p.block_tasks; ++p.block_dependencies;
      if (has_last[static_cast<size_t>(kb) * p.block_count + jb]) ++p.block_dependencies;
    }
    for (uint32_t ib : p.lower_panels[kb]) {
      ++p.block_tasks; ++p.block_dependencies;
      if (has_last[static_cast<size_t>(ib) * p.block_count + kb]) ++p.block_dependencies;
    }
    for (uint32_t ib : p.lower_panels[kb]) for (uint32_t jb : p.upper_panels[kb]) {
      ++p.block_tasks; p.block_dependencies += 2;
      size_t key = static_cast<size_t>(ib) * p.block_count + jb;
      if (has_last[key]) ++p.block_dependencies;
      has_last[key] = 1;
    }
  }
  return p;
}

inline uint64_t mac_hash(uint32_t l, uint32_t u, uint32_t target) {
  uint64_t h = splitmix64(l) ^ ((splitmix64(u) << 21) | (splitmix64(u) >> 43));
  return h ^ ((splitmix64(target) << 42) | (splitmix64(target) >> 22));
}
inline uint64_t div_hash(uint32_t diagonal, uint32_t target) {
  return splitmix64(diagonal ^ 0xd1a1d3U) ^ ((splitmix64(target) << 29) | (splitmix64(target) >> 35));
}

inline void emit_div(const Pattern &p, uint32_t k, uint32_t lpos, StreamSimulator &sim, MethodStats &m) {
  sim.prepare_event(true);
  const Entry &l = p.lower[k][lpos];
  sim.prepare_operands(p.diagonal_line[k], l.line);
  sim.mark(p.div_base[k] + lpos, div_hash(p.diagonal_line[k], l.line));
  sim.access(p.diagonal_line[k], AccessKind::Diagonal);
  sim.access(l.line, AccessKind::DivTarget, true);
  ++m.divisions;
}
inline void emit_mac(const Pattern &p, uint32_t k, uint32_t lpos, uint32_t upos,
                     StreamSimulator &sim, MethodStats &m) {
  sim.prepare_event(false);
  const Entry &l = p.lower[k][lpos]; const Entry &u = p.upper[k][upos];
  uint32_t target = target_line(p, l.index, u.index);
  sim.prepare_operands(l.line, u.line, target);
  uint64_t event = p.mac_base[k] + static_cast<uint64_t>(lpos) * p.upper[k].size() + upos;
  sim.mark(event, mac_hash(l.line, u.line, target));
  sim.access(l.line, AccessKind::LSource);
  sim.access(u.line, AccessKind::USource);
  sim.access(target, AccessKind::MacTarget, true);
  ++m.macs;
}

MethodStats base_stats(const Pattern &p, const std::string &name, uint64_t tasks, uint64_t deps) {
  MethodStats m; m.method = name; m.tasks = tasks; m.dependencies = deps;
  m.metadata_bytes = tasks * kTaskBytes + deps * kDependencyBytes; return m;
}

SimulationResult simulate_operation_column_order(const Pattern &p,
                                                 const std::vector<uint64_t> &caps) {
  MethodStats m = base_stats(p, "operation-column-order", p.operation_tasks,
                             p.operation_dependencies);
  StreamSimulator sim(p, caps, true); auto start = std::chrono::steady_clock::now();
  // Legal scalar left-looking order: finish every k<j update of column j,
  // then divide its strict-lower entries by the completed diagonal U(j,j).
  for (uint32_t j = 0; j < p.n; ++j) {
    for (const UpperRef &ref : p.upper_by_column[j])
      for (uint32_t li = 0; li < p.lower[ref.k].size(); ++li)
        emit_mac(p, ref.k, li, ref.u_pos, sim, m);
    for (uint32_t li = 0; li < p.lower[j].size(); ++li) emit_div(p, j, li, sim, m);
    log_progress(m.method, j, p.n);
  }
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

void execute_segment_task(const Pattern &p, const SegmentTask &task,
                          StreamSimulator &sim, MethodStats &m) {
  for (const Contribution &c : task.contributions)
    for (uint32_t li = c.l.begin; li < c.l.end; ++li)
      emit_mac(p, c.k, li, c.u_pos, sim, m);
  sim.end_task();
  if (task.divisions.end > task.divisions.begin)
    for (uint32_t li = task.divisions.begin; li < task.divisions.end; ++li)
      emit_div(p, task.j, li, sim, m);
  sim.end_task();
}

SimulationResult simulate_segment_native(const Pattern &p, const std::vector<uint64_t> &caps) {
  MethodStats m = base_stats(p, "segment-native", p.segment_tasks, p.segment_dependencies);
  StreamSimulator sim(p, caps); auto start = std::chrono::steady_clock::now();
  uint32_t last_j = kMissing;
  for (const SegmentTask &task : p.segment_schedule) {
    execute_segment_task(p, task, sim, m);
    if (task.j != last_j) { log_progress(m.method, task.j, p.n); last_j = task.j; }
  }
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

SimulationResult simulate_segment_cache_aware_one(const Pattern &p, uint64_t capacity) {
  MethodStats m = base_stats(p, "segment-cache-aware", p.segment_tasks,
                             p.segment_dependencies);
  StreamSimulator sim(p, std::vector<uint64_t>{capacity});
  auto start = std::chrono::steady_clock::now();
  const size_t count = p.segment_schedule.size();
  std::vector<uint32_t> indegree(count, 0);
  std::vector<std::vector<uint32_t>> successors(count);
  const uint32_t segment_count = static_cast<uint32_t>(ceil_div(p.n, p.segment_height));
  std::vector<int32_t> last_in_segment(segment_count, -1), last_in_column(p.n, -1);
  auto add_edge = [&](uint32_t from, uint32_t to) {
    successors[from].push_back(to); ++indegree[to];
  };
  // A task (j,s) consumes L values produced by earlier j in the same segment,
  // and U values produced by earlier row segments of the same target column.
  // These two registered predecessor chains form a legal 2-D wavefront DAG.
  for (uint32_t index = 0; index < count; ++index) {
    const SegmentTask &task = p.segment_schedule[index];
    if (last_in_segment[task.segment] >= 0)
      add_edge(static_cast<uint32_t>(last_in_segment[task.segment]), index);
    if (last_in_column[task.j] >= 0)
      add_edge(static_cast<uint32_t>(last_in_column[task.j]), index);
    last_in_segment[task.segment] = static_cast<int32_t>(index);
    last_in_column[task.j] = static_cast<int32_t>(index);
  }
  std::vector<uint32_t> ready;
  for (uint32_t index = 0; index < count; ++index)
    if (indegree[index] == 0) ready.push_back(index);
  uint64_t completed = 0;
  while (!ready.empty()) {
    size_t best_pos = 0; uint64_t best_hits = 0;
    for (size_t pos = 0; pos < ready.size(); ++pos) {
      const SegmentTask &task = p.segment_schedule[ready[pos]];
      uint64_t hits = sim.cached_footprint_lines(task.footprint_lines);
      const SegmentTask &best = p.segment_schedule[ready[best_pos]];
      if (pos == 0 || hits > best_hits ||
          (hits == best_hits && std::tie(task.j, task.segment) <
                                std::tie(best.j, best.segment))) {
        best_pos = pos; best_hits = hits;
      }
    }
    uint32_t index = ready[best_pos];
    ready[best_pos] = ready.back(); ready.pop_back();
    execute_segment_task(p, p.segment_schedule[index], sim, m); ++completed;
    for (uint32_t next : successors[index]) {
      if (--indegree[next] == 0) ready.push_back(next);
    }
  }
  if (completed != count) throw std::runtime_error("segment cache-aware DAG did not complete");
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

SimulationResult simulate_segment_cache_aware(const Pattern &p,
                                              const std::vector<uint64_t> &caps) {
  SimulationResult merged; bool first = true;
  for (uint64_t capacity : caps) {
    SimulationResult one = simulate_segment_cache_aware_one(p, capacity);
    if (first) { merged.first = one.first; first = false; }
    else {
      const MethodStats &a = merged.first, &b = one.first;
      if (a.macs != b.macs || a.divisions != b.divisions ||
          a.hash_sum != b.hash_sum || a.hash_xor != b.hash_xor ||
          a.hash_sum2 != b.hash_sum2)
        throw std::runtime_error("capacity-specific segment schedules changed event multiset");
      merged.first.seconds += b.seconds;
    }
    merged.second.insert(merged.second.end(), one.second.begin(), one.second.end());
  }
  return merged;
}

SimulationResult simulate_segment_l_affinity(const Pattern &p, const std::vector<uint64_t> &caps) {
  MethodStats m = base_stats(p, "segment-l-affinity", p.segment_tasks, p.segment_dependencies);
  StreamSimulator sim(p, caps); auto start = std::chrono::steady_clock::now();
  for (uint32_t k = 0; k < p.n; ++k) {
    const auto &ls = p.lower[k]; uint32_t begin = 0;
    while (begin < ls.size()) {
      uint32_t segment = ls[begin].index / p.segment_height, end = begin + 1;
      while (end < ls.size() && ls[end].index / p.segment_height == segment) ++end;
      for (uint32_t li = begin; li < end; ++li) emit_div(p, k, li, sim, m);
      sim.end_task();
      for (uint32_t ui = 0; ui < p.upper[k].size(); ++ui) {
        for (uint32_t li = begin; li < end; ++li) emit_mac(p, k, li, ui, sim, m);
        sim.end_task();
      }
      begin = end;
    }
    log_progress(m.method, k, p.n);
  }
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

void emit_block_update(const Pattern &p, uint32_t kb, uint32_t ib, uint32_t jb,
                       StreamSimulator &sim, MethodStats &m) {
  uint32_t kbegin = kb * p.block_size, kend = std::min(p.n, kbegin + p.block_size);
  struct ColumnContribution {
    uint32_t j, k, upos;
    Range lower;
  };
  std::vector<ColumnContribution> columns;
  for (uint32_t k = kbegin; k < kend; ++k) {
    Range lr = block_range(p.lower[k], ib, p.block_size);
    Range ur = block_range(p.upper[k], jb, p.block_size);
    for (uint32_t ui = ur.begin; ui < ur.end; ++ui)
      columns.push_back(ColumnContribution{p.upper[k][ui].index, k, ui, lr});
  }
  std::sort(columns.begin(), columns.end(), [](const ColumnContribution &a,
                                                const ColumnContribution &b) {
    return std::tie(a.j, a.k, a.upos) < std::tie(b.j, b.k, b.upos);
  });
  for (const ColumnContribution &column : columns)
    for (uint32_t li = column.lower.begin; li < column.lower.end; ++li)
      emit_mac(p, column.k, li, column.upos, sim, m);
  sim.end_task();
}

void emit_getrf(const Pattern &p, uint32_t kb, StreamSimulator &sim, MethodStats &m) {
  uint32_t kbegin = kb * p.block_size, kend = std::min(p.n, kbegin + p.block_size);
  // Column-oriented diagonal factorization.  Before column j is divided,
  // finish every in-block contribution L(:,k)U(k,j), k<j.  The resulting
  // atom order is j -> k -> i, followed by the divisions of column j.
  for (uint32_t j = kbegin; j < kend; ++j) {
    for (const UpperRef &ref : p.upper_by_column[j]) {
      if (ref.k < kbegin || ref.k >= kend) continue;
      Range lr = block_range(p.lower[ref.k], kb, p.block_size);
      for (uint32_t li = lr.begin; li < lr.end; ++li)
        emit_mac(p, ref.k, li, ref.u_pos, sim, m);
    }
    Range lr = block_range(p.lower[j], kb, p.block_size);
    for (uint32_t li = lr.begin; li < lr.end; ++li) emit_div(p, j, li, sim, m);
  }
  sim.end_task();
}

void emit_gessm(const Pattern &p, uint32_t kb, uint32_t jb,
                StreamSimulator &sim, MethodStats &m) {
  uint32_t kbegin = kb * p.block_size, kend = std::min(p.n, kbegin + p.block_size);
  uint32_t jbegin = jb * p.block_size, jend = std::min(p.n, jbegin + p.block_size);
  // Every upper-panel column is an independent triangular solve.  Complete
  // it in j -> k -> i order so U(k,j) is consumed down the target column.
  for (uint32_t j = jbegin; j < jend; ++j) {
    for (const UpperRef &ref : p.upper_by_column[j]) {
      if (ref.k < kbegin || ref.k >= kend) continue;
      Range lr = block_range(p.lower[ref.k], kb, p.block_size);
      for (uint32_t li = lr.begin; li < lr.end; ++li)
        emit_mac(p, ref.k, li, ref.u_pos, sim, m);
    }
  }
  sim.end_task();
}

void emit_tstrf(const Pattern &p, uint32_t ib, uint32_t kb,
                StreamSimulator &sim, MethodStats &m) {
  uint32_t kbegin = kb * p.block_size, kend = std::min(p.n, kbegin + p.block_size);
  uint32_t ibegin = ib * p.block_size, iend = std::min(p.n, ibegin + p.block_size);
  // Every lower-panel row is an independent right-side triangular solve.
  // For a fixed i, divide L(i,k) and immediately apply its remaining U row:
  // i -> k -> division -> j.
  for (uint32_t i = ibegin; i < iend; ++i) {
    for (const LowerRef &ref : p.lower_by_row[i]) {
      if (ref.k < kbegin || ref.k >= kend) continue;
      emit_div(p, ref.k, ref.l_pos, sim, m);
      Range ur = block_range(p.upper[ref.k], kb, p.block_size);
      for (uint32_t ui = ur.begin; ui < ur.end; ++ui)
        emit_mac(p, ref.k, ref.l_pos, ui, sim, m);
    }
  }
  sim.end_task();
}

SimulationResult simulate_block_left_looking(const Pattern &p,
                                             const std::vector<uint64_t> &caps) {
  MethodStats m = base_stats(p, "block", p.block_tasks, p.block_dependencies);
  StreamSimulator sim(p, caps); auto start = std::chrono::steady_clock::now();
  for (uint32_t qb = 0; qb < p.block_count; ++qb) {
    // Complete each target diagonal/panel with every previous pivot block,
    // then immediately run the task that produces the next L/U factors.
    for (uint32_t pb = 0; pb < qb; ++pb)
      emit_block_update(p, pb, qb, qb, sim, m);
    emit_getrf(p, qb, sim, m);
    for (uint32_t jb : p.upper_panels[qb]) {
      for (uint32_t pb = 0; pb < qb; ++pb)
        emit_block_update(p, pb, qb, jb, sim, m);
      emit_gessm(p, qb, jb, sim, m);
    }
    for (uint32_t ib : p.lower_panels[qb]) {
      for (uint32_t pb = 0; pb < qb; ++pb)
        emit_block_update(p, pb, ib, qb, sim, m);
      emit_tstrf(p, ib, qb, sim, m);
    }
    log_progress(m.method, qb, p.block_count);
  }
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

SimulationResult simulate_block_right_looking(const Pattern &p,
                                              const std::vector<uint64_t> &caps,
                                              const std::string &method) {
  MethodStats m = base_stats(p, method, p.block_tasks, p.block_dependencies);
  StreamSimulator sim(p, caps); auto start = std::chrono::steady_clock::now();
  for (uint32_t kb = 0; kb < p.block_count; ++kb) {
    emit_getrf(p, kb, sim, m);
    for (uint32_t jb : p.upper_panels[kb]) emit_gessm(p, kb, jb, sim, m);
    for (uint32_t ib : p.lower_panels[kb]) emit_tstrf(p, ib, kb, sim, m);
    for (uint32_t ib : p.lower_panels[kb])
      for (uint32_t jb : p.upper_panels[kb])
        emit_block_update(p, kb, ib, jb, sim, m);
    log_progress(m.method, kb, p.block_count);
  }
  std::vector<CacheResult> out; sim.finish(m, out);
  m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return {std::move(m), std::move(out)};
}

SimulationResult simulate_block_kij_jki_inner(const Pattern &p,
                                              const std::vector<uint64_t> &caps) {
  return simulate_block_right_looking(p, caps, "block-kij-jki-inner");
}

SimulationResult make_operation_matched(const Pattern &p, const SimulationResult &source,
                                        const std::string &name) {
  SimulationResult result = source;
  result.first.method = name;
  result.first.tasks = p.operation_tasks;
  result.first.dependencies = p.operation_dependencies;
  result.first.metadata_bytes = p.operation_tasks * kTaskBytes +
                                p.operation_dependencies * kDependencyBytes;
  return result;
}

std::vector<uint64_t> parse_capacities(const std::string &text) {
  std::vector<uint64_t> out; std::stringstream stream(text); std::string item;
  while (std::getline(stream, item, ',')) {
    if (item.empty()) continue;
    uint64_t scale = 1; char suffix = item.back();
    if (suffix == 'K' || suffix == 'k') { scale = 1ULL << 10; item.pop_back(); }
    else if (suffix == 'M' || suffix == 'm') { scale = 1ULL << 20; item.pop_back(); }
    else if (suffix == 'G' || suffix == 'g') { scale = 1ULL << 30; item.pop_back(); }
    out.push_back(std::stoull(item) * scale);
  }
  if (out.empty()) throw std::runtime_error("no cache capacities supplied");
  return out;
}

std::set<std::string> parse_methods(const std::string &text) {
  static const std::map<std::string, std::string> aliases = {
      {"OC", "operation-column-order"},
      {"OS", "operation-segment-order"},
      {"OB", "operation-block-order"},
      {"SN", "segment-native"},
      {"SL", "segment-l-affinity"},
      {"SC", "segment-cache-aware"},
      {"B", "block"},
      {"BRJ", "block-kij-jki-inner"},
  };
  std::set<std::string> methods;
  if (text == "all" || text == "ALL") {
    for (const auto &entry : aliases) methods.insert(entry.second);
    return methods;
  }
  std::stringstream stream(text);
  std::string item;
  while (std::getline(stream, item, ',')) {
    if (item.empty()) continue;
    auto alias = aliases.find(item);
    if (alias != aliases.end()) {
      methods.insert(alias->second);
      continue;
    }
    bool known = false;
    for (const auto &entry : aliases) {
      if (item == entry.second) { known = true; break; }
    }
    if (!known) throw std::runtime_error("unknown method selector: " + item);
    methods.insert(item);
  }
  if (methods.empty()) throw std::runtime_error("no trajectory methods supplied");
  return methods;
}

void write_outputs(const std::string &dir, const Pattern &p, const std::vector<SimulationResult> &all) {
  std::filesystem::create_directories(dir);
  const MethodStats &reference = all.front().first;
  for (const auto &result : all) {
    const auto &m = result.first;
    if (m.macs != p.macs || m.divisions != p.divisions || m.unique_events != p.events ||
        m.hash_sum != reference.hash_sum || m.hash_xor != reference.hash_xor ||
        m.hash_sum2 != reference.hash_sum2 || m.unique_read_lines != reference.unique_read_lines ||
        m.unique_write_lines != reference.unique_write_lines || m.read_hash != reference.read_hash ||
        m.write_hash != reference.write_hash)
      throw std::runtime_error("methods do not cover the same in-place LU event/address multiset");
  }
  uint64_t compulsory = (reference.unique_read_lines + reference.unique_write_lines) * p.line_bytes;
  uint64_t flops = 2 * p.macs + p.divisions;
  std::ofstream hierarchy(dir + "/full_lu_hierarchy_traffic.csv");
  if (!hierarchy) throw std::runtime_error("cannot create hierarchy traffic report");
  hierarchy << "method,trajectory,shared_capacity_bytes,transfer_bytes,pe_count,local_capacity_required_bytes,"
               "staging_tasks,split_tasks,status,ddr_to_shared_bytes,shared_to_ddr_bytes,"
               "ddr_shared_traffic_bytes,shared_to_local_bytes,local_to_shared_bytes,"
               "local_to_pe_bytes,pe_to_local_bytes,logical_flops,ddr_shared_bytes_per_flop,"
               "input_batches,output_batches,shared_evictions,ddr_reload_bytes,"
               "total_capacity_bytes,cache_capacity_bytes,local_budget_bytes,local_chunks,"
               "local_capacity_flushes,local_split_tasks\n";
  const std::map<std::string, std::string> hierarchy_methods = {
      {"operation-column-order", "OC"}, {"segment-native", "SN"},
      {"segment-l-affinity", "SL"}, {"block-kij-jki-inner", "BRJ"}};
  for (const auto &result : all) {
    auto alias = hierarchy_methods.find(result.first.method);
    if (alias == hierarchy_methods.end()) continue;
    for (const CacheResult &r : result.second) {
      const auto &h = r.hierarchy;
      if (p.local_budget_bytes && h.peak_local_lines * p.line_bytes > p.local_budget_bytes)
        throw std::runtime_error("local peak exceeds the fixed budget");
      hierarchy << alias->second << ',' << result.first.method << ',' << r.capacity_bytes - p.local_budget_bytes << ','
                << p.line_bytes << ",1," << h.peak_local_lines * p.line_bytes << ','
                << h.staging_tasks << ',' << h.split_tasks << ',';
      if (h.local_read_records != 3 * p.macs + 2 * p.divisions ||
          h.local_write_records != p.macs + p.divisions)
        throw std::runtime_error("hierarchy PE access coverage differs from LU events");
      uint64_t reads = h.ddr.reads() * p.line_bytes, writes = h.ddr.writebacks * p.line_bytes;
      if (h.ddr.reads() < result.first.unique_read_lines)
        throw std::runtime_error("DDR input traffic is below compulsory reads");
      hierarchy << "ok," << reads << ',' << writes << ',' << reads + writes << ','
                << h.shared_to_local * p.line_bytes << ',' << h.local_to_shared * p.line_bytes << ','
                << h.local_read_records * kRecordBytes << ',' << h.local_write_records * kRecordBytes << ','
                << flops << ',' << std::setprecision(12)
                << (flops ? static_cast<double>(reads + writes) / flops : 0.0) << ','
                << h.input_batches << ',' << h.output_batches << ',' << h.ddr.evictions << ','
                << reads - result.first.unique_read_lines * p.line_bytes << ','
                << (p.local_budget_bytes ? r.capacity_bytes : 0) << ',' << r.capacity_bytes << ','
                << p.local_budget_bytes << ',' << h.local_chunks << ',' << h.local_capacity_flushes << ','
                << h.local_split_tasks << '\n';
    }
  }
  std::ofstream traffic(dir + "/full_lu_inplace_cache_traffic.csv");
  traffic << "method,capacity_bytes,cache_line_bytes,tasks,dependencies,metadata_bytes,macs,divisions,logical_flops";
  for (const char *name : kAccessNames) traffic << ',' << name << "_misses";
  traffic << ",read_misses,writebacks,data_bytes,compulsory_bytes,traffic_amplification,data_bytes_per_flop,total_bytes_with_metadata\n";
  auto write_traffic_row = [&](const std::string &method, uint64_t tasks, uint64_t dependencies,
                               uint64_t metadata, const MethodStats &m, const CacheResult &cache) {
    uint64_t reads = cache.stats.reads();
    uint64_t bytes = (reads + cache.stats.writebacks) * p.line_bytes;
    traffic << method << ',' << cache.capacity_bytes << ',' << p.line_bytes << ',' << tasks << ',' << dependencies << ','
            << metadata << ',' << m.macs << ',' << m.divisions << ',' << flops;
    for (uint64_t value : cache.stats.misses) traffic << ',' << value;
    traffic << ',' << reads << ',' << cache.stats.writebacks << ',' << bytes << ',' << compulsory << ','
            << std::setprecision(12) << static_cast<double>(bytes) / compulsory << ','
            << static_cast<double>(bytes) / flops << ',' << bytes + metadata << '\n';
  };
  for (const auto &result : all) for (const CacheResult &cache : result.second) {
    const auto &m = result.first;
    write_traffic_row(m.method, m.tasks, m.dependencies, m.metadata_bytes, m, cache);
  }
  std::ofstream audit(dir + "/full_lu_inplace_event_audit.csv");
  audit << "method,macs,divisions,unique_events,duplicate_events,event_hash_sum,event_hash_xor,event_hash_sum2,unique_read_lines,unique_write_lines,read_hash,write_hash,elapsed_seconds\n";
  for (const auto &result : all) {
    const auto &m = result.first;
    audit << m.method << ',' << m.macs << ',' << m.divisions << ',' << m.unique_events << ','
          << m.duplicate_events << ',' << m.hash_sum << ',' << m.hash_xor << ',' << m.hash_sum2 << ','
          << m.unique_read_lines << ',' << m.unique_write_lines << ',' << m.read_hash << ',' << m.write_hash
          << ',' << std::fixed << std::setprecision(6) << m.seconds << '\n';
  }
  std::ofstream report(dir + "/full_lu_inplace_report.json");
  report << "{\n"
         << "  \"schema\": \""
         << (all.size() == 8 ? "full-lu-inplace-lru-v4-eight-trajectories"
                             : "full-lu-inplace-lru-v4-selected-trajectories")
         << "\",\n"
         << "  \"scope\": \"complete strict LU: all i>k,j>k MACs plus strict-L divisions\",\n"
         << "  \"address_model\": \"canonical CSC factor union; FP32+uint32 8-byte records; L/U/diagonal updated in place\",\n"
         << "  \"cache_policy\": \"fully associative " << p.line_bytes
         << "-byte write-back/write-allocate LRU\",\n"
         << "  \"cache_line_bytes\": " << p.line_bytes << ",\n"
         << "  \"block_size\": " << p.block_size << ",\n"
         << "  \"segment_height\": " << p.segment_height << ",\n"
         << "  \"records\": " << p.input_records << ",\n"
         << "  \"factor_lines\": " << p.total_lines << ",\n"
         << "  \"macs\": " << p.macs << ",\n"
         << "  \"divisions\": " << p.divisions << ",\n"
         << "  \"logical_flops\": " << flops << ",\n"
         << "  \"unique_read_lines\": " << reference.unique_read_lines << ",\n"
         << "  \"unique_write_lines\": " << reference.unique_write_lines << ",\n"
         << "  \"compulsory_bytes\": " << compulsory << ",\n"
         << "  \"event_multisets_identical\": true,\n"
         << "  \"address_sets_identical\": true,\n"
         << "  \"hierarchy_schema\": \"" << (p.local_budget_bytes ? "full-lu-fixed-total-v3" : "full-lu-batched-shared-v2") << "\",\n"
         << "  \"local_budget_bytes\": " << p.local_budget_bytes << ",\n"
         << "  \"fixed_total_capacity\": " << (p.local_budget_bytes ? "true" : "false") << ",\n"
         << "  \"hierarchy\": \"DDR <-> shared <-> local <-> PE; shared LRU retained across batches/tasks; one active PE; positive local budget is subtracted from total capacity while cache receives the entire total; zero local budget means unbounded legacy local; data capacities exclude tags/control metadata\",\n"
         << "  \"hierarchy_local_policy\": \"greedy consecutive whole-event chunks within the local budget; flush dirty local lines and release local at chunk/task completion; preserve original arithmetic order; no extra double buffer\",\n"
         << "  \"hierarchy_batch_policy\": \"ascending distinct chunk input lines in batches bounded by shared capacity; compute chunk; return ascending full dirty lines without DDR read-allocate; final shared dirty flush\",\n"
         << "  \"hierarchy_staging\": \"OC: consecutive same-kind events in bundles of at most 16; SN: target segment updates then separate divisions; SL: pivot/row-segment divisions then each U contribution; BRJ: GETRF/GESSM/TSTRF/SSSSM kernel tasks\",\n"
         << "  \"methods\": [";
  for (size_t index = 0; index < all.size(); ++index) {
    if (index) report << ", ";
    report << '"' << all[index].first.method << '"';
  }
  report << "],\n"
         << "  \"operation_segment_order_semantics\": \"exact segment-native trace with operation-VLIW16 metadata\",\n"
         << "  \"operation_block_order_semantics\": \"exact target-resident block trace with operation-VLIW16 metadata\",\n"
         << "  \"block_semantics\": \"legal target-resident left-looking completion of diagonal/panel blocks before GETRF/GESSM/TSTRF; every SSSSM block uses j,k,i atoms\",\n"
         << "  \"factor_kernel_semantics\": \"GETRF and GESSM are column-oriented j,k,i; TSTRF is row-oriented i,k,j; GETRF/TSTRF divisions precede same-pivot updates\",\n"
         << "  \"block_kij_jki_inner_semantics\": \"strict right-looking K,I,J tasks with oriented factor kernels and j,k,i SSSSM atoms\"\n"
         << "}\n";
}

}  // namespace

int main(int argc, char **argv) {
  try {
    if (argc < 6 || argc > 9) {
      std::cerr << "usage: " << argv[0]
                << " MATRIX BLOCK_SIZE SEGMENT_HEIGHT CACHE_SIZES OUTPUT_DIR"
                << " [CACHE_LINE_BYTES=64] [METHODS=all] [LOCAL_BYTES=0; positive means capacities are total budgets]\n";
      return 2;
    }
    std::string matrix = argv[1], output = argv[5];
    uint32_t block_size = std::stoul(argv[2]), segment_height = std::stoul(argv[3]);
    uint32_t line_bytes = argc >= 7 ? std::stoul(argv[6]) : kDefaultLineBytes;
    if (line_bytes < kRecordBytes || line_bytes % kRecordBytes != 0 ||
        (line_bytes & (line_bytes - 1)) != 0)
      throw std::runtime_error("cache line must be a power of two and a multiple of the 8-byte record");
    std::set<std::string> selected = parse_methods(argc >= 8 ? argv[7] : "all");
    auto capacities = parse_capacities(argv[4]);
    uint64_t local_budget = 0;
    if (argc >= 9 && std::string(argv[8]) != "0") {
      auto local_sizes = parse_capacities(argv[8]);
      if (local_sizes.size() != 1) throw std::runtime_error("specify one local budget for all methods");
      local_budget = local_sizes.front();
      if (local_budget % line_bytes || local_budget < 3ULL * line_bytes)
        throw std::runtime_error("local budget must be line-aligned and hold at least three lines");
      for (uint64_t total : capacities)
        if (total <= local_budget) throw std::runtime_error("total capacity must exceed local budget");
    }
    auto build_start = std::chrono::steady_clock::now();
    Pattern p = build_pattern(matrix, block_size, segment_height, line_bytes);
    p.local_budget_bytes = local_budget;
    std::cerr << "PB_FULL_LU_INPLACE_BUILD n=" << p.n << " records=" << p.input_records
              << " lines=" << p.total_lines << " line_bytes=" << p.line_bytes
              << " macs=" << p.macs << " divisions=" << p.divisions
              << " operation_tasks=" << p.operation_tasks << " segment_tasks=" << p.segment_tasks
              << " block_tasks=" << p.block_tasks << " seconds="
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - build_start).count() << '\n';
    auto wants = [&](const std::string &method) { return selected.count(method) != 0; };
    std::map<std::string, std::future<SimulationResult>> jobs;
    if (wants("operation-column-order"))
      jobs.emplace("operation-column-order", std::async(std::launch::async,
          simulate_operation_column_order, std::cref(p), std::cref(capacities)));
    if (wants("segment-native") || wants("operation-segment-order"))
      jobs.emplace("segment-native", std::async(std::launch::async,
          simulate_segment_native, std::cref(p), std::cref(capacities)));
    if (wants("segment-l-affinity"))
      jobs.emplace("segment-l-affinity", std::async(std::launch::async,
          simulate_segment_l_affinity, std::cref(p), std::cref(capacities)));
    if (wants("segment-cache-aware"))
      jobs.emplace("segment-cache-aware", std::async(std::launch::async,
          simulate_segment_cache_aware, std::cref(p), std::cref(capacities)));
    if (wants("block") || wants("operation-block-order"))
      jobs.emplace("block", std::async(std::launch::async,
          simulate_block_left_looking, std::cref(p), std::cref(capacities)));
    if (wants("block-kij-jki-inner"))
      jobs.emplace("block-kij-jki-inner", std::async(std::launch::async,
          simulate_block_kij_jki_inner, std::cref(p), std::cref(capacities)));
    std::map<std::string, SimulationResult> direct;
    for (auto &job : jobs) direct.emplace(job.first, job.second.get());
    std::vector<SimulationResult> all;
    const std::array<std::string, 8> method_order = {
        "operation-column-order", "operation-segment-order", "operation-block-order",
        "segment-native", "segment-l-affinity", "segment-cache-aware", "block",
        "block-kij-jki-inner"};
    for (const std::string &method : method_order) {
      if (!wants(method)) continue;
      if (method == "operation-segment-order")
        all.push_back(make_operation_matched(p, direct.at("segment-native"), method));
      else if (method == "operation-block-order")
        all.push_back(make_operation_matched(p, direct.at("block"), method));
      else
        all.push_back(std::move(direct.at(method)));
    }
    write_outputs(output, p, all);
    for (const auto &result : all)
      std::cout << "PB_FULL_LU_INPLACE_METHOD method=" << result.first.method
                << " events=" << result.first.unique_events << " seconds=" << result.first.seconds << '\n';
    std::cout << "PB_FULL_LU_INPLACE_PASS output=" << output << '\n';
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "PB_FULL_LU_INPLACE_ERROR " << e.what() << '\n'; return 1;
  }
}
