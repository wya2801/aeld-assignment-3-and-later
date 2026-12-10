#include "threading.h"
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>

// Optional: use these functions to add debug or error prints to your application
#define DEBUG_LOG(msg,...)
//#define DEBUG_LOG(msg,...) printf("threading: " msg "\n" , ##__VA_ARGS__)
#define ERROR_LOG(msg,...) printf("threading ERROR: " msg "\n" , ##__VA_ARGS__)

void* threadfunc(void* thread_param)
{
    struct thread_data* thread_func_args = (struct thread_data *) thread_param;
    thread_func_args->thread_complete_success = false;

    int stat_sleepA = usleep(thread_func_args->obtain_ms * 1000);
    int stat_lock = pthread_mutex_lock(thread_func_args->mutex);
    int stat_sleepB = usleep(thread_func_args->release_ms * 1000);
    int stat_unlock = pthread_mutex_unlock(thread_func_args->mutex);

    if (stat_sleepA == 0 && stat_lock == 0 && stat_sleepB == 0 && stat_unlock == 0) {
        thread_func_args->thread_complete_success = true;
    }
    return thread_param;
}


bool start_thread_obtaining_mutex(pthread_t *thread, pthread_mutex_t *mutex,int obtain_ms, int release_ms)
{
    struct thread_data *data = malloc(sizeof(struct thread_data));

    data->mutex = mutex;
    data->obtain_ms = obtain_ms;
    data->release_ms = release_ms;

    if (pthread_create(thread, NULL, threadfunc, data) != 0) {
        ERROR_LOG("pthread_create failed");
        return false;
    }

    return true;
}

