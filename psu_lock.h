#ifndef PSU_LOCK_H
#define PSU_LOCK_H

#ifdef __cplusplus
extern "C" {
#endif

void psu_init_lock(unsigned int lockno);
void psu_mutex_lock(unsigned int lockno);
void psu_mutex_unlock(unsigned int lockno);

#ifdef __cplusplus
}
#endif

#endif
