#include "../../csp_semaphore.h"

#include <inttypes.h>
#include <csp/csp.h>
#include <csp/csp_debug.h>
#include <csp/csp_hooks.h>

#include <pthread.h>
#include <time.h>

#ifdef __APPLE__

void csp_bin_sem_init(csp_bin_sem_t * sem) {
	pthread_mutex_init(&sem->mutex, NULL);
	pthread_cond_init(&sem->cond, NULL);
	sem->value = 1;
}

int csp_bin_sem_wait(csp_bin_sem_t * sem, unsigned int timeout) {

	int ret = CSP_SEMAPHORE_OK;
	int use_timeout = (timeout != CSP_MAX_TIMEOUT);
	struct timespec ts;

	if (use_timeout) {
		if (clock_gettime(CLOCK_REALTIME, &ts)) {
			return CSP_SEMAPHORE_ERROR;
		}

		uint32_t sec = timeout / 1000;
		uint32_t nsec = (timeout - 1000 * sec) * 1000000;

		ts.tv_sec += sec;
		ts.tv_nsec += nsec;
		if (ts.tv_nsec >= 1000000000) {
			ts.tv_sec++;
			ts.tv_nsec -= 1000000000;
		}
	}

	pthread_mutex_lock(&sem->mutex);
	while (sem->value <= 0) {
		int wait_ret;
		if (use_timeout) {
			wait_ret = pthread_cond_timedwait(&sem->cond, &sem->mutex, &ts);
		} else {
			wait_ret = pthread_cond_wait(&sem->cond, &sem->mutex);
		}
		if (wait_ret != 0) {
			ret = CSP_SEMAPHORE_ERROR;
			break;
		}
	}
	if (ret == CSP_SEMAPHORE_OK) {
		sem->value--;
	}
	pthread_mutex_unlock(&sem->mutex);

	return ret;
}

int csp_bin_sem_post(csp_bin_sem_t * sem) {

	pthread_mutex_lock(&sem->mutex);
	if (sem->value < 1) {
		sem->value++;
	}
	pthread_cond_signal(&sem->cond);
	pthread_mutex_unlock(&sem->mutex);

	return CSP_SEMAPHORE_OK;
}

#else

#include <semaphore.h>

void csp_bin_sem_init(csp_bin_sem_t * sem) {

	sem_init((sem_t *) sem, 0, 1);
}

int csp_bin_sem_wait(csp_bin_sem_t * sem, unsigned int timeout) {

	int ret;

	if (timeout == CSP_MAX_TIMEOUT) {
		ret = sem_wait((sem_t *) sem);
	} else {
		struct timespec ts;
		if (clock_gettime(CLOCK_REALTIME, &ts)) {
			return CSP_SEMAPHORE_ERROR;
		}

		uint32_t sec = timeout / 1000;
		uint32_t nsec = (timeout - 1000 * sec) * 1000000;

		ts.tv_sec += sec;

		if (ts.tv_nsec + nsec >= 1000000000) {
			ts.tv_sec++;
		}

		ts.tv_nsec = (ts.tv_nsec + nsec) % 1000000000;

		ret = sem_timedwait((sem_t *) sem, &ts);
	}

	if (ret != 0)
		return CSP_SEMAPHORE_ERROR;

	return CSP_SEMAPHORE_OK;
}

int csp_bin_sem_post(csp_bin_sem_t * sem) {

	int value;
	sem_getvalue((sem_t *) sem, &value);
	if (value > 0) {
		return CSP_SEMAPHORE_OK;
	}

	if (sem_post((sem_t *) sem) == 0) {
		return CSP_SEMAPHORE_OK;
	}

	return CSP_SEMAPHORE_ERROR;
}

#endif

/* Mutex of the connection pool (POSIX and macOS). The timeout is not used: the locked steps are
 * short. The mutex checks errors: a second lock by the same thread and an unlock by a thread
 * that does not hold it return an error instead of a deadlock or undefined behaviour. */
void csp_mutex_init(csp_mutex_t * mutex) {
	pthread_mutexattr_t attr;
	if ((pthread_mutexattr_init(&attr) != 0) ||
	    (pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) != 0) ||
	    (pthread_mutex_init(mutex, &attr) != 0)) {
		csp_panic("Mutex init failed");
		while (1);
	}
	pthread_mutexattr_destroy(&attr);
}

int csp_mutex_lock(csp_mutex_t * mutex, unsigned int timeout) {
	(void)timeout;
	return (pthread_mutex_lock(mutex) == 0) ? CSP_SEMAPHORE_OK : CSP_SEMAPHORE_ERROR;
}

int csp_mutex_unlock(csp_mutex_t * mutex) {
	return (pthread_mutex_unlock(mutex) == 0) ? CSP_SEMAPHORE_OK : CSP_SEMAPHORE_ERROR;
}
