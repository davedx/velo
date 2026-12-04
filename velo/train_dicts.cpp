#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct Doc {
    std::string kind;
    std::string data;
};

static std::vector<Doc> load_train(const std::string& corpus_dir) {
    std::vector<Doc> docs;
    std::ifstream in(corpus_dir + "/manifest.jsonl");
    std::string line;
    auto extract_str = [](const std::string& s, const std::string& key) -> std::string {
        std::string pat = "\"" + key + "\": \"";
        size_t pos = s.find(pat);
        if (pos == std::string::npos) return "";
        pos += pat.size();
        size_t end = s.find('"', pos);
        return (end == std::string::npos) ? "" : s.substr(pos, end - pos);
    };
    while (std::getline(in, line)) {
        if (extract_str(line, "split") != "train") continue;
        std::string kind = extract_str(line, "kind");
        std::string full = corpus_dir + "/" + extract_str(line, "body_file");
        std::ifstream f(full, std::ios::binary | std::ios::ate);
        if (!f) continue;
        size_t sz = static_cast<size_t>(f.tellg());
        f.seekg(0);
        std::string buf(sz, '\0');
        f.read(buf.data(), static_cast<std::streamsize>(sz));
        docs.push_back({kind, std::move(buf)});
    }
    return docs;
}

// Train a 16 KiB cross-document frequency-ranked prefix dictionary with overlap packing.
// Hottest strings are placed at the END of the 16 KiB buffer for minimal match offsets!
static std::vector<uint8_t> train_class_dict(const std::vector<const std::string*>& docs, size_t dict_cap = 16384) {
    struct Stats {
        uint32_t total_count = 0;
        uint32_t doc_count = 0;
        uint32_t last_doc = UINT32_MAX;
    };

    const int lengths[] = {32, 24, 16, 12, 8, 6, 4};
    std::unordered_map<std::string, Stats> counts;
    counts.reserve(300000);

    for (uint32_t di = 0; di < docs.size(); ++di) {
        const std::string& s = *docs[di];
        // Stride sampling for huge files so one 1MB doc doesn't dominate
        size_t stride = (s.size() > 150000) ? 2 : 1;
        for (int L : lengths) {
            if (s.size() < static_cast<size_t>(L)) continue;
            for (size_t i = 0; i + static_cast<size_t>(L) <= s.size(); i += stride) {
                std::string sub = s.substr(i, static_cast<size_t>(L));
                auto& st = counts[sub];
                st.total_count++;
                if (st.last_doc != di) {
                    st.last_doc = di;
                    st.doc_count++;
                }
            }
        }
    }

    struct Cand {
        std::string str;
        double score;
        uint32_t doc_count;
    };
    std::vector<Cand> cands;
    cands.reserve(60000);
    uint32_t min_docs = (docs.size() >= 3) ? 2 : 1;

    for (auto& [str, st] : counts) {
        if (st.doc_count < min_docs || st.total_count < 3) continue;
        // Skip trivial all-space or single-char runs (LZ handles RLE/rep trivially)
        bool all_same = true;
        for (size_t k = 1; k < str.size(); ++k) {
            if (str[k] != str[0]) { all_same = false; break; }
        }
        if (all_same) continue;
        // Cross-document generalization score: doc_count^1.5 * log2(total_count) * (len - 2.2)
        double doc_w = static_cast<double>(st.doc_count);
        double cnt_w = static_cast<double>(std::min<uint32_t>(st.total_count, 5000));
        double sc = doc_w * doc_w * (1.0 + cnt_w / (doc_w + 5.0)) * (static_cast<double>(str.size()) - 2.2);
        cands.push_back({str, sc, st.doc_count});
    }

    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        return a.score > b.score;
    });

    // Greedily pick non-redundant strings into a buffer, ordered from hottest first,
    // then reverse-pack so hottest sit at the END of the 16 KiB buffer!
    std::vector<std::string> selected;
    selected.reserve(2048);
    std::string packed;
    packed.reserve(dict_cap + 64);

    // Quick 4-gram index of already packed bytes to avoid redundant substrings
    std::unordered_set<std::string> covered;
    covered.reserve(32768);

    for (const auto& c : cands) {
        if (packed.size() >= dict_cap) break;
        if (covered.count(c.str)) continue;
        // Check if substring is already present in `packed`
        if (packed.find(c.str) != std::string::npos) {
            covered.insert(c.str);
            continue;
        }
        // Try overlap merge at end of `packed` (1..6 bytes) to pack denser!
        size_t best_ov = 0;
        size_t max_ov = std::min<size_t>({packed.size(), c.str.size() - 1, 8});
        for (size_t ov = max_ov; ov >= 1; --ov) {
            if (packed.compare(packed.size() - ov, ov, c.str, 0, ov) == 0) {
                best_ov = ov;
                break;
            }
        }
        size_t add_len = c.str.size() - best_ov;
        if (packed.size() + add_len > dict_cap) continue;
        packed.append(c.str, best_ov, add_len);
        selected.push_back(c.str);
        covered.insert(c.str);
    }

    // Now reverse the order of `selected` chunks so the HOTTEST strings sit at the END of the 16 KiB dict!
    std::string final_dict;
    final_dict.reserve(dict_cap);
    for (auto it = selected.rbegin(); it != selected.rend(); ++it) {
        const std::string& s = *it;
        size_t best_ov = 0;
        size_t max_ov = std::min<size_t>({final_dict.size(), s.size() - 1, 8});
        for (size_t ov = max_ov; ov >= 1; --ov) {
            if (final_dict.compare(final_dict.size() - ov, ov, s, 0, ov) == 0) {
                best_ov = ov;
                break;
            }
        }
        size_t add_len = s.size() - best_ov;
        if (final_dict.size() + add_len <= dict_cap) {
            final_dict.append(s, best_ov, add_len);
        }
    }

    std::vector<uint8_t> out(final_dict.begin(), final_dict.end());
    std::printf("  trained dict: %zu bytes (%zu selected strings from %zu docs)\n",
                out.size(), selected.size(), docs.size());
    return out;
}

static void emit_array(std::ofstream& out, const char* name, const std::vector<uint8_t>& data) {
    out << "alignas(64) static const uint8_t " << name << "[" << data.size() << "] = {\n";
    for (size_t i = 0; i < data.size(); ++i) {
        if (i % 24 == 0) out << "    ";
        out << static_cast<unsigned>(data[i]) << ",";
        if (i % 24 == 23 || i + 1 == data.size()) out << "\n";
    }
    out << "};\n\n";
}

int main(int argc, char** argv) {
    std::string corpus = (argc > 1) ? argv[1] : "/tmp/velo-web-corpus";
    std::string out_hpp = (argc > 2) ? argv[2] : "velo/velo_web_dicts.hpp";
    auto docs = load_train(corpus);
    std::map<std::string, std::vector<const std::string*>> by_kind;
    for (const auto& d : docs) by_kind[d.kind].push_back(&d.data);

    std::printf("Training 4x16KiB Modern Web Dictionaries from %zu TRAIN docs...\n", docs.size());
    std::printf("HTML:\n"); auto d_html = train_class_dict(by_kind["html"], 16384);
    std::printf("CSS:\n");  auto d_css  = train_class_dict(by_kind["css"],  16384);
    std::printf("JS:\n");   auto d_js   = train_class_dict(by_kind["js"],   16384);
    std::printf("JSON:\n"); auto d_json = train_class_dict(by_kind["json"], 16384);

    std::ofstream out(out_hpp);
    out << "#pragma once\n#include <cstddef>\n#include <cstdint>\n\nnamespace velo {\n\n";
    emit_array(out, "VELO_DICT_HTML", d_html);
    emit_array(out, "VELO_DICT_CSS",  d_css);
    emit_array(out, "VELO_DICT_JS",   d_js);
    emit_array(out, "VELO_DICT_JSON", d_json);
    out << "}  // namespace velo\n";
    std::printf("Wrote %s (total %zu bytes)\n", out_hpp.c_str(),
                d_html.size() + d_css.size() + d_js.size() + d_json.size());
    return 0;
}
