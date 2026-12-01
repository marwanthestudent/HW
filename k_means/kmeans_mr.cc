#include "../psu_dsm_system.h"
#include "../psu_mr.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>

constexpr int MAX_POINTS = 10000;
constexpr int MAX_CENTROIDS = 16;

struct Point {
    double x;
    double y;
};

struct KMeansInput {
    int n;
    int c;
    Point points[MAX_POINTS];
    Point centroids[MAX_CENTROIDS];
};

// Page-aligned so each mapper writes to its own DSM page (no false sharing).
struct alignas(4096) MapSlot {
    double sum_x[MAX_CENTROIDS];
    double sum_y[MAX_CENTROIDS];
    int count[MAX_CENTROIDS];
};

// Page-aligned so each reducer writes to its own centroid's DSM page.
struct alignas(4096) ReduceSlot {
    double x;
    double y;
};

static int g_my_id = 0;
static int g_nthreads = 1;
static int g_num_centroids = 4;

static double round2(double v) {
    double r = std::round(v * 100.0) / 100.0;
    return (r == -0.0) ? 0.0 : r;
}

void *map_kmeans(void *inpdata, void *opdata) {
    KMeansInput *inp = static_cast<KMeansInput *>(inpdata);
    MapSlot *slots = static_cast<MapSlot *>(opdata);
    MapSlot &my_slot = slots[g_my_id];

    for (int k = 0; k < inp->c; ++k) {
        my_slot.sum_x[k] = 0.0;
        my_slot.sum_y[k] = 0.0;
        my_slot.count[k] = 0;
    }

    int start = (inp->n * g_my_id) / g_nthreads;
    int end = (inp->n * (g_my_id + 1)) / g_nthreads;

    for (int i = start; i < end; ++i) {
        double px = inp->points[i].x;
        double py = inp->points[i].y;

        int best = 0;
        double best_dist = 1e30;

        for (int k = 0; k < inp->c; ++k) {
            double dx = px - inp->centroids[k].x;
            double dy = py - inp->centroids[k].y;
            double dist = std::sqrt(dx * dx + dy * dy);
            if (dist < best_dist) {
                best_dist = dist;
                best = k;
            }
        }

        my_slot.sum_x[best] += px;
        my_slot.sum_y[best] += py;
        my_slot.count[best] += 1;
    }

    return nullptr;
}

void *reduce_kmeans(void *inpdata, void *opdata) {
    MapSlot *map_slots = static_cast<MapSlot *>(inpdata);
    ReduceSlot *out_slots = static_cast<ReduceSlot *>(opdata);

    for (int k = 0; k < g_num_centroids; ++k) {
        if (k % g_nthreads != g_my_id)
            continue;

        double total_x = 0.0;
        double total_y = 0.0;
        int total_count = 0;

        for (int m = 0; m < g_nthreads; ++m) {
            total_x += map_slots[m].sum_x[k];
            total_y += map_slots[m].sum_y[k];
            total_count += map_slots[m].count[k];
        }

        double new_x = (total_count > 0) ? round2(total_x / total_count) : 0.0;
        double new_y = (total_count > 0) ? round2(total_y / total_count) : 0.0;

        out_slots[k].x = new_x;
        out_slots[k].y = new_y;

        std::cout << "Centroid " << k << ": " << new_x << " " << new_y << "\n";
    }

    return nullptr;
}

int main(int argc, char *argv[]) {
    if (argc < 4) {
        std::printf("Usage: %s <input_file> <process_num> <total_processes>\n",
                    argv[0]);
        return 1;
    }

    const char *input_file = argv[1];
    g_my_id = std::atoi(argv[2]);
    g_nthreads = std::atoi(argv[3]);

    psu_mr_setup(static_cast<unsigned int>(g_nthreads));

    KMeansInput *inp = static_cast<KMeansInput *>(
        psu_dsm_malloc(const_cast<char *>("km_input"), sizeof(KMeansInput)));
    MapSlot *map_out = static_cast<MapSlot *>(psu_dsm_malloc(
        const_cast<char *>("km_map_out"), g_nthreads * sizeof(MapSlot)));
    ReduceSlot *red_out = static_cast<ReduceSlot *>(psu_dsm_malloc(
        const_cast<char *>("km_red_out"), MAX_CENTROIDS * sizeof(ReduceSlot)));

    // Worker 0 loads the input file into shared DSM memory.
    if (g_my_id == 0) {
        std::ifstream in(input_file);
        if (!in.is_open()) {
            std::cerr << "Cannot open " << input_file << "\n";
            return 1;
        }
        in >> inp->n >> inp->c;
        for (int i = 0; i < inp->n; ++i) {
            in >> inp->points[i].x >> inp->points[i].y;
        }
        for (int k = 0; k < inp->c; ++k) {
            in >> inp->centroids[k].x >> inp->centroids[k].y;
        }
    }

    // Wait for Worker 0 to finish loading the input data.
    psu_mr_barrier();
    g_num_centroids = inp->c;

    // Run 1 iteration of K-Means via Map-Reduce.
    psu_mr_map(map_kmeans, inp, map_out);
    psu_mr_reduce(reduce_kmeans, map_out, red_out);

    // Worker 0 writes the c final centroids in order to output.txt.
    if (g_my_id == 0) {
        std::ofstream out("output.txt");
        for (int k = 0; k < g_num_centroids; ++k) {
            out << red_out[k].x << " " << red_out[k].y;
            if (k + 1 < g_num_centroids)
                out << "\n";
        }
    }
    return 0;
}
