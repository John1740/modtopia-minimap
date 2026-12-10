/* SPDX-License-Identifier: MIT */
#ifndef MINIMAP_MAP_WORKER_H
#define MINIMAP_MAP_WORKER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
typedef HANDLE MapWorker;
typedef LPTHREAD_START_ROUTINE MapWorkerTask;
#define MAP_WORKER_TASK DWORD WINAPI
#define MAP_WORKER_RESULT 0

static inline bool map_worker_active(const MapWorker *worker) { return *worker != NULL; }
static inline bool map_worker_start(MapWorker *worker, MapWorkerTask task, void *arg) {
    *worker = CreateThread(NULL, 0, task, arg, 0, NULL);
    return map_worker_active(worker);
}
static inline bool map_worker_collect(MapWorker *worker) {
    if (!map_worker_active(worker) || WaitForSingleObject(*worker, 0) != WAIT_OBJECT_0)
        return false;
    CloseHandle(*worker);
    *worker = NULL;
    return true;
}
static inline uint64_t map_milliseconds(void) { return GetTickCount64(); }
#else
#include <pthread.h>
#include <stddef.h>
#include <time.h>

typedef struct {
    pthread_t thread;
    bool active;
} MapWorker;
typedef void *(*MapWorkerTask)(void *);
#define MAP_WORKER_TASK void *
#define MAP_WORKER_RESULT NULL

static inline bool map_worker_active(const MapWorker *worker) { return worker->active; }
static inline bool map_worker_start(MapWorker *worker, MapWorkerTask task, void *arg) {
    worker->active = pthread_create(&worker->thread, NULL, task, arg) == 0;
    return worker->active;
}
static inline bool map_worker_collect(MapWorker *worker) {
    if (!worker->active || pthread_tryjoin_np(worker->thread, NULL) != 0) return false;
    worker->active = false;
    return true;
}
static inline uint64_t map_milliseconds(void) {
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return 0;
    return (uint64_t)value.tv_sec * 1000 + (uint64_t)value.tv_nsec / 1000000;
}
#endif
#endif
