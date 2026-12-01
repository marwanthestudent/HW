#ifndef PSU_DSM_SYSTEM_H
#define PSU_DSM_SYSTEM_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void* psu_dsm_ptr_t;

psu_dsm_ptr_t psu_dsm_malloc(char* name, size_t size);
void psu_dsm_register_datasegment(void* psu_ds_start, size_t psu_ds_size);

#ifdef __cplusplus
}
#endif

#endif // PSU_DSM_SYSTEM_H
