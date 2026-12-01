#include "../psu_dsm_system.h"
#include "../psu_mr.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

constexpr size_t TEXT_BUF_SIZE = 256 * 1024;
constexpr size_t SLOT_SIZE     = 128 * 1024; // 128 KB per worker (page-aligned)

static int g_my_id = 0;
static int g_nthreads = 1;

void* wordcount_map(void* inpdata, void* opdata) {
    const char* text = static_cast<const char*>(inpdata);
    size_t len = std::strlen(text);

    // Split text across mappers without cutting any word in half
    size_t start = (len * g_my_id) / g_nthreads;
    size_t end   = (len * (g_my_id + 1)) / g_nthreads;

    if (g_my_id > 0 && start > 0 && !std::isspace(static_cast<unsigned char>(text[start - 1]))) {
        while (start < len && !std::isspace(static_cast<unsigned char>(text[start]))) {
            start++;
        }
    }
    if (g_my_id < g_nthreads - 1 && end > 0 && !std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        while (end < len && !std::isspace(static_cast<unsigned char>(text[end]))) {
            end++;
        }
    }

    // count words in [start, end)
    std::map<std::string, int> counts;
    std::string word;
    for (size_t i = start; i < end; ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isspace(c)) {
            if (!word.empty()) {
                counts[word]++;
                word.clear();
            }
        } else {
            word.push_back(static_cast<char>(c));
        }
    }
    if (!word.empty()) {
        counts[word]++;
    }

    // serialize into this mapper's slot as "word\tcount\n"
    std::ostringstream oss;
    for (const auto& kv : counts) {
        oss << kv.first << "\t" << kv.second << "\n";
    }
    std::string out_str = oss.str();

    char* my_slot = static_cast<char*>(opdata) + g_my_id * SLOT_SIZE;
    std::memcpy(my_slot, out_str.c_str(), out_str.size() + 1);
    return nullptr;
}

void* wordcount_reduce(void* ipdata, void* opdata) {
    std::map<std::string, int> totals;
    std::hash<std::string> hasher;

    // Read every mapper's slot and accumulate words belonging to this reducer.
    for (int m = 0; m < g_nthreads; ++m) {
        const char* slot = static_cast<const char*>(ipdata) + m * SLOT_SIZE;
        std::istringstream iss(slot);
        std::string word;
        int count = 0;
        while (iss >> word >> count) {
            if (static_cast<int>(hasher(word) % g_nthreads) == g_my_id) {
                totals[word] += count;
            }
        }
    }

    // write final "word : count\n" lines into this reducer's slot
    std::ostringstream oss;
    for (const auto& kv : totals) {
        oss << kv.first << " : " << kv.second << "\n";
    }
    std::string out_str = oss.str();

    char* my_slot = static_cast<char*>(opdata) + g_my_id * SLOT_SIZE;
    std::memcpy(my_slot, out_str.c_str(), out_str.size() + 1);
    return nullptr;
}

int main(int argc, char* argv[]) {
    if (argc < 4) {
        std::printf("Usage: %s <input_file> <process_num> <total_processes>\n", argv[0]);
        return 1;
    }

    const char* input_file = argv[1];
    g_my_id = std::atoi(argv[2]);
    g_nthreads = std::atoi(argv[3]);

    psu_mr_setup(static_cast<unsigned int>(g_nthreads));

    char* inp_buf = static_cast<char*>(
        psu_dsm_malloc(const_cast<char*>("wc_input"), TEXT_BUF_SIZE));
    char* map_out = static_cast<char*>(
        psu_dsm_malloc(const_cast<char*>("wc_map_out"), g_nthreads * SLOT_SIZE));
    char* red_out = static_cast<char*>(
        psu_dsm_malloc(const_cast<char*>("wc_red_out"), g_nthreads * SLOT_SIZE));

    // worker 0 loads the input file into shared DSM memory
    if (g_my_id == 0) {
        std::ifstream in(input_file);
        if (!in.is_open()) {
            std::cerr << "Cannot open " << input_file << "\n";
            return 1;
        }
        std::ostringstream ss;
        ss << in.rdbuf();
        std::string content = ss.str();
        std::memcpy(inp_buf, content.c_str(), content.size() + 1);
    }

    // wait for worker 0 to finish loading the input text
    psu_mr_barrier();

    // Run Map and Reduce phases
    psu_mr_map(wordcount_map, inp_buf, map_out);
    psu_mr_reduce(wordcount_reduce, map_out, red_out);

    // worker 0 prints all reducer outputs
    if (g_my_id == 0) {
        for (int r = 0; r < g_nthreads; ++r) {
            std::cout << (red_out + r * SLOT_SIZE);
        }
    }

    return 0;
}
