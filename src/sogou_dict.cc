// Usage:
//   sogou_dict [raw_dir [words_out [bigrams_out [rare_out]]]]
//   sogou_dict --files sys.bin py.bin bigram.bin sw_sys.bin
//       [words_out [bigrams_out [rare_out]]]

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <ios>
#include <iterator>
#include <ostream>
#include <string>
#include <vector>

namespace {

using std::size_t;
using std::string;
using std::vector;

typedef vector<unsigned char> Bytes;

Bytes ReadFile(const string& path) {
  std::ifstream in(path.c_str(), std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in),
               std::istreambuf_iterator<char>());
}

unsigned ReadUint16(const Bytes& data, size_t at) {
  return data[at] | (static_cast<unsigned>(data[at + 1]) << 8);
}

unsigned long ReadUint32(const Bytes& data, size_t at) {
  return ReadUint16(data, at) |
         (static_cast<unsigned long>(ReadUint16(data, at + 2)) << 16);
}

long ReadInt16(const Bytes& data, size_t at) {
  const long value = ReadUint16(data, at);
  return value < 0x8000 ? value : value - 0x10000L;
}

class BitReader {
 public:
  BitReader(const Bytes& data, size_t byte) : data_(data), bit_(8 * byte) {}

  unsigned long Take(unsigned width) {
    size_t byte = bit_ / 8;
    const unsigned shift = bit_ % 8;
    unsigned long value = 0;
    for (unsigned n = 0; n < shift + width; n += 8) {
      value |= static_cast<unsigned long>(data_[byte++]) << n;
    }
    bit_ += width;
    return (value >> shift) & ((1UL << width) - 1);
  }

  void Skip(unsigned width) { bit_ += width; }

 private:
  const Bytes& data_;
  size_t bit_;
};

string BmpToUtf8(unsigned unit) {
  string text;
  if (unit < 0x80) {
    text += static_cast<char>(unit);
  } else if (unit < 0x800) {
    text += static_cast<char>(0xc0 | (unit >> 6));
    text += static_cast<char>(0x80 | (unit & 0x3f));
  } else {
    text += static_cast<char>(0xe0 | (unit >> 12));
    text += static_cast<char>(0x80 | ((unit >> 6) & 0x3f));
    text += static_cast<char>(0x80 | (unit & 0x3f));
  }
  return text;
}

vector<string> ReadLabels(const Bytes& py) {
  const size_t slot_units = ReadUint16(py, 0x0c);
  const size_t slot_count = ReadUint16(py, 0x0e);
  vector<string> labels(slot_count);
  for (size_t id = 0; id < slot_count; ++id) {
    const size_t slot = 0x10 + 2 * slot_units * id;
    for (size_t j = 0; j < slot_units; ++j) {
      const unsigned unit = ReadUint16(py, slot + 2 * j);
      if (unit == 0) {
        break;
      }
      labels[id] += BmpToUtf8(unit);
    }
  }
  const string extra = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  for (size_t i = 0; i < extra.size(); ++i) {
    labels.push_back(string(1, extra[i]));
  }
  return labels;
}

struct Entry {
  string text;
  string reading;
};

void WriteLine(std::ostream& out, const string& text, const string& reading,
               unsigned long weight) {
  out << text << '\t' << reading << '\t' << weight << '\n';
}

vector<Entry> WriteWords(const Bytes& sys, const vector<string>& labels,
                         std::ostream& out) {
  const size_t banks = ReadUint16(sys, 0x0a);
  const size_t widths = ReadUint16(sys, 0x0c);
  const size_t lengths = ReadUint16(sys, 0x0e);
  const size_t width_table = ReadUint16(sys, 0x08) + 4 * banks;
  const size_t directory = width_table + 4 * widths;
  const size_t blocks = banks * lengths * widths;
  const size_t char_directory = directory + 8 * blocks;
  const size_t char_table = sys.size() - ReadUint32(sys, char_directory);

  const unsigned cost_bits = sys[0x1c];
  const unsigned flag_bits = sys[0x1d];
  const unsigned row_bytes = sys[0x1e];
  const unsigned id_bits = sys[0x23];
  const unsigned long max_cost = (1UL << cost_bits) - 1;
  vector<Entry> by_id(1UL << id_bits);
  vector<Entry> rows(ReadUint32(sys, char_directory + 4));

  for (size_t r = 0; r < rows.size(); ++r) {
    BitReader bits(sys, char_table + r * row_bytes);
    Entry& row = rows[r];
    row.text = BmpToUtf8(bits.Take(sys[0x1f]));
    row.reading = labels[bits.Take(sys[0x20])];
    const bool standalone = bits.Take(sys[0x21]) != 0;
    const unsigned long cost = bits.Take(cost_bits);
    // Flags and character class precede the fixed ID.
    bits.Skip(flag_bits + sys[0x22]);
    const size_t id = bits.Take(id_bits);
    if (id != 0) {
      by_id[id] = row;
    }
    if (standalone) {
      WriteLine(out, row.text, row.reading, max_cost - cost);
    }
  }

  size_t block_start = char_directory + 8;
  for (size_t b = 0; b < blocks; ++b) {
    const size_t desc = directory + 8 * b;
    const size_t count = ReadUint32(sys, desc + 4);
    const size_t length = 2 + (b / widths) % lengths;
    const unsigned width = ReadUint32(sys, width_table + 4 * (b % widths));
    // Only block boundaries are byte-aligned.
    BitReader bits(sys, block_start);
    for (size_t i = 0; i < count; ++i) {
      Entry word;
      for (size_t j = 0; j < length; ++j) {
        const Entry& row = rows[bits.Take(width)];
        word.text += row.text;
        if (j != 0) {
          word.reading += ' ';
        }
        word.reading += row.reading;
      }
      const unsigned long cost = bits.Take(cost_bits);
      const unsigned long flags = bits.Take(flag_bits);
      if (flags & 0x10) {
        by_id[bits.Take(id_bits)] = word;
      }
      if (bits.Take(sys[0x24])) {
        bits.Skip(sys[0x25]);
      }
      if (bits.Take(sys[0x26])) {
        bits.Skip(sys[0x27]);
      }
      WriteLine(out, word.text, word.reading, max_cost - cost);
    }
    block_start += ReadUint32(sys, desc);
  }
  return by_id;
}

// In SGSB and SGSW the section descriptor follows the header and its extension.
size_t SectionOffset(const Bytes& data) {
  return ReadUint32(data, 0x04) + ReadUint32(data, 0x18);
}

void WriteBigrams(const Bytes& bi, const vector<Entry>& by_id,
                  std::ostream& out) {
  const size_t extension = ReadUint32(bi, 0x04);
  // Missing-edge cost: +400 in this build.
  long worst_cost = ReadInt16(bi, extension + 8);
  long adjustments[16];
  for (unsigned code = 0; code < 16; ++code) {
    adjustments[code] = ReadInt16(bi, extension + 10 + 2 * code);
    worst_cost = std::max(worst_cost, adjustments[code]);
  }

  const size_t desc = SectionOffset(bi);
  const size_t edges = ReadUint32(bi, desc + 0x0c);
  const size_t relative = ReadUint32(bi, desc + 0x20);
  const size_t row_count = ReadUint32(bi, desc + 0x28);
  const size_t bases = ReadUint32(bi, desc + 0x3c);
  const size_t group_size = ReadUint32(bi, desc + 0x4c);
  vector<size_t> starts(row_count + 1);
  for (size_t id = 0; id < row_count; ++id) {
    starts[id] = ReadUint32(bi, bases + 4 * (id / group_size)) +
                 ReadUint16(bi, relative + 2 * id);
  }
  // No relative start after the last row.
  starts[row_count] = ReadUint32(bi, desc + 8);

  for (size_t id = 0; id < row_count; ++id) {
    const Entry& from = by_id[id];
    for (size_t i = starts[id]; i < starts[id + 1]; ++i) {
      const size_t edge = edges + 3 * i;
      const unsigned tag = bi[edge + 2];
      const size_t dest = ReadUint16(bi, edge) | ((tag & 0x10UL) << 12);
      const Entry& to = by_id[dest];
      WriteLine(out, from.text + to.text, from.reading + ' ' + to.reading,
                worst_cost - adjustments[tag & 0x0f]);
    }
  }
}

// SGSW holds the BMP candidates; the separate SGSE file holds surrogate pairs.
void WriteRare(const Bytes& sw, const vector<string>& labels,
               std::ostream& out) {
  const size_t desc = SectionOffset(sw);
  const size_t count = ReadUint32(sw, desc + 8);
  const size_t records = ReadUint32(sw, desc + 0x0c);
  const size_t starts = ReadUint32(sw, desc + 0x20);
  const size_t buckets = ReadUint32(sw, desc + 0x28);
  for (size_t id = 0; id < buckets; ++id) {
    const size_t begin = ReadUint16(sw, starts + 2 * id);
    const size_t end =
        id + 1 < buckets ? ReadUint16(sw, starts + 2 * (id + 1)) : count;
    for (size_t i = begin; i < end; ++i) {
      const unsigned unit = ReadUint16(sw, records + 5 * i + 3);
      if (unit < 0xd800 || unit > 0xdfff) {
        WriteLine(out, BmpToUtf8(unit), labels[id], 0);
      }
    }
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  std::string sys_path;
  std::string py_path;
  std::string bigram_path;
  std::string rare_path;
  int arg = 1;
  if (arg < argc && std::string(argv[arg]) == "--files") {
    ++arg;
    sys_path = argv[arg++];
    py_path = argv[arg++];
    bigram_path = argv[arg++];
    rare_path = argv[arg++];
  } else {
    const std::string dir =
        arg < argc ? argv[arg++]
                   : "./com.sohu.inputmethod.sogouoem/resources/assets/raw";
    sys_path = dir + "/sgim_sys.bin";
    py_path = dir + "/sgim_py.bin";
    bigram_path = dir + "/sgim_gd_bigram.bin";
    rare_path = dir + "/sgim_gd_sw_sys.bin";
  }
  std::ofstream words(arg < argc ? argv[arg++] : "./sogou_words.txt",
                      std::ios::binary);
  std::ofstream bigrams(arg < argc ? argv[arg++] : "./sogou_bigrams.txt",
                        std::ios::binary);
  std::ofstream rare(arg < argc ? argv[arg++] : "./sogou_rare.txt",
                     std::ios::binary);

  const std::vector<std::string> labels = ReadLabels(ReadFile(py_path));
  const std::vector<Entry> by_id =
      WriteWords(ReadFile(sys_path), labels, words);
  WriteBigrams(ReadFile(bigram_path), by_id, bigrams);
  WriteRare(ReadFile(rare_path), labels, rare);
  return 0;
}
