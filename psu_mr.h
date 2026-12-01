#ifndef PSU_MR_H
#define PSU_MR_H

#ifdef __cplusplus
extern "C" {
#endif

void psu_mr_setup(unsigned int nthreads);
void psu_mr_barrier(void);
void psu_mr_map(void* (*map_fp)(void*, void*), void* inpdata, void* opdata);
void psu_mr_reduce(void* (*reduce_fp)(void*, void*), void* ipdata, void* opdata);

#ifdef __cplusplus
}
#endif

#endif // PSU_MR_H
