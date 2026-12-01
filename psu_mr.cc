#include "psu_mr.h"
#include "psu_dsm_system.h"
#include "psu_lock.h"

#include <unistd.h>

#define MR_BARRIER_LOCK 99
#define MAX_BARRIER_ROUNDS 1023

struct BarrierPage {
    int init_done;
    int remaining[MAX_BARRIER_ROUNDS];
};

static unsigned int g_nthreads = 1;
static BarrierPage* g_barrier = nullptr;
static int g_round = 0;

extern "C" {

void psu_mr_setup(unsigned int nthreads) {
    g_nthreads = nthreads;
    g_round = 0;

    psu_init_lock(MR_BARRIER_LOCK);
    g_barrier = static_cast<BarrierPage*>(
        psu_dsm_malloc(const_cast<char*>("__PSU_MR_BARRIER__"), sizeof(BarrierPage)));

    psu_mutex_lock(MR_BARRIER_LOCK);
    if (g_barrier->init_done == 0) {
        for (int i = 0; i < MAX_BARRIER_ROUNDS; ++i) {
            g_barrier->remaining[i] = static_cast<int>(nthreads);
        }
        g_barrier->init_done = 1;
    }
    psu_mutex_unlock(MR_BARRIER_LOCK);
}

void psu_mr_barrier(void) {
    int r = g_round++;

    psu_mutex_lock(MR_BARRIER_LOCK);
    g_barrier->remaining[r]--;
    psu_mutex_unlock(MR_BARRIER_LOCK);

    volatile int* slot = &g_barrier->remaining[r];
    while (*slot > 0) {
        usleep(1000); // Avoid hammering the Directory Server in a tight spin
    }
}

void psu_mr_map(void* (*map_fp)(void*, void*), void* inpdata, void* opdata) {
    map_fp(inpdata, opdata);
    psu_mr_barrier();
}

void psu_mr_reduce(void* (*reduce_fp)(void*, void*), void* ipdata, void* opdata) {
    reduce_fp(ipdata, opdata);
    psu_mr_barrier();
}

} // extern "C"
