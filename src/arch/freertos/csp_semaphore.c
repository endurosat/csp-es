#include "../../csp_semaphore.h"

#include <FreeRTOS.h>
#include <semphr.h>

#include <csp/csp_debug.h>
#include <csp/csp.h>
#include <csp/csp_hooks.h>

#if 1


void csp_bin_sem_init(csp_bin_sem_t * sem) {
	*((TaskHandle_t *) sem) = NULL;
	return;
}

int csp_bin_sem_wait(csp_bin_sem_t * sem, unsigned int timeout) {

	*((TaskHandle_t *) sem) = xTaskGetCurrentTaskHandle();

	if (timeout != CSP_MAX_TIMEOUT) {
		timeout = timeout / portTICK_PERIOD_MS;
	}
	if (ulTaskNotifyTake(true, timeout) >= 1) {
		return CSP_SEMAPHORE_OK;
	}
	return CSP_SEMAPHORE_ERROR;
	
}

int csp_bin_sem_post(csp_bin_sem_t * sem) {

	if (*((TaskHandle_t *) sem) != NULL) {
		xTaskNotifyGive(*(TaskHandle_t *) sem);
	}
	return CSP_SEMAPHORE_OK;
}

#else

void csp_bin_sem_init(csp_bin_sem_t * sem) {
	xSemaphoreCreateBinaryStatic((StaticQueue_t *) sem);
	xSemaphoreGive((QueueHandle_t) sem);
}

int csp_bin_sem_wait(csp_bin_sem_t * sem, unsigned int timeout) {

	if (timeout != CSP_MAX_TIMEOUT) {
		timeout = timeout / portTICK_PERIOD_MS;
	}
	if (xSemaphoreTake((QueueHandle_t) sem, timeout) == pdPASS) {
		return CSP_SEMAPHORE_OK;
	}
	return CSP_SEMAPHORE_ERROR;
}

int csp_bin_sem_post(csp_bin_sem_t * sem) {

	if (xSemaphoreGive((QueueHandle_t) sem) == pdPASS) {
		return CSP_SEMAPHORE_OK;
	}
	return CSP_SEMAPHORE_ERROR;
}

#endif

/* Mutex of the connection pool. A FreeRTOS mutex has priority inheritance: a low priority
 * task that closes a connection cannot block the CSP router for longer than its own short
 * locked step. */
void csp_mutex_init(csp_mutex_t * mutex) {
	mutex->handle = xSemaphoreCreateMutexStatic(&mutex->storage);
	if (mutex->handle == NULL) {
		csp_panic("Mutex init failed");
		while (1);
	}
}

int csp_mutex_lock(csp_mutex_t * mutex, unsigned int timeout) {

	if (mutex->handle == NULL) {
		/* Not initialised: csp_init() was not called */
		return CSP_SEMAPHORE_ERROR;
	}

	if (timeout == CSP_MAX_TIMEOUT) {
		/* portMAX_DELAY waits for ever only if INCLUDE_vTaskSuspend is 1; otherwise it is a
		 * finite timeout (0xFFFF ticks with 16-bit ticks), so take again until locked */
		while (xSemaphoreTake(mutex->handle, portMAX_DELAY) != pdPASS) {
		}
		return CSP_SEMAPHORE_OK;
	}

	if (xSemaphoreTake(mutex->handle, timeout / portTICK_PERIOD_MS) == pdPASS) {
		return CSP_SEMAPHORE_OK;
	}
	return CSP_SEMAPHORE_ERROR;
}

int csp_mutex_unlock(csp_mutex_t * mutex) {

	if (mutex->handle == NULL) {
		return CSP_SEMAPHORE_ERROR;
	}
	if (xSemaphoreGive(mutex->handle) == pdPASS) {
		return CSP_SEMAPHORE_OK;
	}
	return CSP_SEMAPHORE_ERROR;
}
