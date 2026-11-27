

#pragma once

#include "csp/autoconfig.h"

#define CSP_SEMAPHORE_OK    0
#define CSP_SEMAPHORE_ERROR -1

#if defined(__APPLE__)
#include <pthread.h>
typedef struct {
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	int value;
} csp_bin_sem_t;
typedef pthread_mutex_t csp_mutex_t;
#elif (CSP_POSIX || __DOXYGEN__)
#include <semaphore.h>
#include <pthread.h>
typedef sem_t csp_bin_sem_t;
typedef pthread_mutex_t csp_mutex_t;
#elif (CSP_WINDOWS)
#include <windows.h>
typedef HANDLE csp_bin_sem_t;
typedef CRITICAL_SECTION csp_mutex_t;
#elif (CSP_FREERTOS)
#include <FreeRTOS.h>
#include <task.h>
#include <semphr.h>
#if !configUSE_MUTEXES || !configSUPPORT_STATIC_ALLOCATION
#error "csp_mutex_t needs configUSE_MUTEXES and configSUPPORT_STATIC_ALLOCATION set to 1 in FreeRTOSConfig.h"
#endif
typedef TaskHandle_t csp_bin_sem_t;
/** Mutex with priority inheritance, static storage */
typedef struct {
	StaticSemaphore_t storage;
	SemaphoreHandle_t handle;
} csp_mutex_t;
#elif (CSP_ZEPHYR)
#include <zephyr/kernel.h>
typedef struct k_sem csp_bin_sem_t;
typedef struct k_mutex csp_mutex_t;
#endif

/**
 * initialize a binary semaphore with static storage
 * The semaphore is created in state \a unlocked (value 1).
 * On platforms supporting max values, the semaphore is created with a max value of 1, hence the naming \a binary.
 */
void csp_bin_sem_init(csp_bin_sem_t * sem);

/**
 * Wait/lock semaphore
 * @param[in] timeout timeout in mS. Use #CSP_MAX_TIMEOUT for no timeout, e.g. wait forever until locked.
 * @return #CSP_SEMAPHORE_OK on success, otherwise #CSP_SEMAPHORE_ERROR
 */
int csp_bin_sem_wait(csp_bin_sem_t * sem, unsigned int timeout);

/**
 * Signal/unlock semaphore
 * @return #CSP_SEMAPHORE_OK on success, otherwise #CSP_SEMAPHORE_ERROR
 */
int csp_bin_sem_post(csp_bin_sem_t * sem);

/* The result of a lock or unlock must be checked: an ignored failure leaves the caller
 * without mutual exclusion, or the mutex locked for ever */
#if defined(__GNUC__) || defined(__clang__)
#define CSP_MUST_CHECK __attribute__((warn_unused_result))
#else
#define CSP_MUST_CHECK
#endif

/**
 * Initialize a mutex with static storage. The mutex is created unlocked.
 * Used by the connection pool to make the delivery of a packet into a connection
 * and the close of the connection atomic.
 */
void csp_mutex_init(csp_mutex_t * mutex);

/**
 * Lock a mutex. Never lock twice from the same task, and never lock from an ISR.
 *
 * Per port:
 * - POSIX and macOS: an error-checking pthread mutex. The timeout is ignored: the call waits
 *   until locked. A second lock by the same thread returns #CSP_SEMAPHORE_ERROR.
 * - FreeRTOS: a mutex with priority inheritance. #CSP_MAX_TIMEOUT waits until locked, also
 *   where portMAX_DELAY is finite (INCLUDE_vTaskSuspend set to 0). Use before
 *   csp_mutex_init() returns #CSP_SEMAPHORE_ERROR.
 * - Zephyr: a k_mutex, which is recursive: a second lock by the same thread succeeds.
 * - Windows: a critical section. The timeout is ignored: the call waits until locked. It is
 *   recursive: a second lock by the same thread succeeds and does not block. The call
 *   always returns #CSP_SEMAPHORE_OK, because EnterCriticalSection() returns no result.
 *
 * @param[in] timeout timeout in mS. Use #CSP_MAX_TIMEOUT to wait until locked.
 * @return #CSP_SEMAPHORE_OK on success, otherwise #CSP_SEMAPHORE_ERROR
 */
CSP_MUST_CHECK int csp_mutex_lock(csp_mutex_t * mutex, unsigned int timeout);

/**
 * Unlock a mutex that the calling task holds.
 *
 * Per port:
 * - POSIX, macOS and Zephyr: an unlock by a task that does not hold the mutex returns
 *   #CSP_SEMAPHORE_ERROR.
 * - FreeRTOS: an unlock that FreeRTOS refuses returns #CSP_SEMAPHORE_ERROR. With
 *   configASSERT() off, FreeRTOS does not refuse an unlock by another task: that unlock
 *   releases the mutex for the task that holds it.
 * - Windows: always returns #CSP_SEMAPHORE_OK, because LeaveCriticalSection() returns no
 *   result. An unlock by a thread that does not hold the critical section is not detected
 *   and leaves it in an undefined state.
 *
 * @return #CSP_SEMAPHORE_OK on success, otherwise #CSP_SEMAPHORE_ERROR
 */
CSP_MUST_CHECK int csp_mutex_unlock(csp_mutex_t * mutex);
