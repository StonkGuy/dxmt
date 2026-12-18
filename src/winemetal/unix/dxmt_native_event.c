/*
 * Native Win32-style events with lockless signaled tracking and lazy pipe
 * creation for cross-process fd export.
 */

#include "dxmt_native_event.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EVT_MAGIC 0x54564544u /* 'DEVT' */

struct dxmt_evt_core {
  _Atomic uint32_t refs;
  _Atomic bool signaled;
  int manual_reset; /* immutable after creation */
  pthread_mutex_t mtx;
  pthread_cond_t cond;
  uint32_t waiters;
  int pipe_r; /* read end handed out (dup'd) by dxmt_event_dup_fd */
  int pipe_w; /* write end poked alongside signaled state */
};

struct dxmt_evt {
  uint32_t magic;
  struct dxmt_evt_core *core;
};

static struct dxmt_evt *
as_event(void *h) {
  struct dxmt_evt *e = h;
  if (!e || e->magic != EVT_MAGIC)
    return NULL;
  return e;
}

static inline void
set_cloexec_nonblock(int fd) {
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  fcntl(fd, F_SETFL, O_NONBLOCK);
}

static void
pipe_write_token(int w) {
  if (w < 0)
    return;
  const uint8_t b = 1;
  ssize_t n;
  do {
    n = write(w, &b, 1);
  } while (n < 0 && errno == EINTR);
  /* EAGAIN: a token is already pending — the "signaled" edge is preserved. */
}

static void
pipe_drain(int r) {
  if (r < 0)
    return;
  uint8_t buf[64];
  ssize_t n;
  do {
    n = read(r, buf, sizeof(buf));
  } while (n > 0 || (n < 0 && errno == EINTR));
}

static void
event_signal_core(struct dxmt_evt_core *c) {
  pthread_mutex_lock(&c->mtx);
  atomic_store_explicit(&c->signaled, true, memory_order_release);
  if (c->pipe_w >= 0)
    pipe_write_token(c->pipe_w);
  if (c->waiters > 0) {
    if (c->manual_reset)
      pthread_cond_broadcast(&c->cond);
    else
      pthread_cond_signal(&c->cond);
  }
  pthread_mutex_unlock(&c->mtx);
}

static void
event_clear_core(struct dxmt_evt_core *c) {
  pthread_mutex_lock(&c->mtx);
  atomic_store_explicit(&c->signaled, false, memory_order_release);
  if (c->pipe_r >= 0)
    pipe_drain(c->pipe_r);
  pthread_mutex_unlock(&c->mtx);
}

static void
core_unref(struct dxmt_evt_core *c) {
  if (atomic_fetch_sub_explicit(&c->refs, 1, memory_order_acq_rel) != 1)
    return;
  if (c->pipe_r >= 0)
    close(c->pipe_r);
  if (c->pipe_w >= 0)
    close(c->pipe_w);
  pthread_cond_destroy(&c->cond);
  pthread_mutex_destroy(&c->mtx);
  free(c);
}

void *
dxmt_event_create(int manual_reset, int initial_state) {
  struct dxmt_evt_core *c = calloc(1, sizeof(*c));
  if (!c)
    return NULL;
  atomic_init(&c->refs, 1);
  atomic_init(&c->signaled, initial_state != 0);
  c->manual_reset = manual_reset != 0;
  pthread_mutex_init(&c->mtx, NULL);
  pthread_cond_init(&c->cond, NULL);
  c->waiters = 0;
  c->pipe_r = -1;
  c->pipe_w = -1;

  struct dxmt_evt *e = malloc(sizeof(*e));
  if (!e) {
    core_unref(c);
    return NULL;
  }
  e->magic = EVT_MAGIC;
  e->core = c;
  return e;
}

void
dxmt_event_signal(void *handle) {
  struct dxmt_evt *e = as_event(handle);
  if (e)
    event_signal_core(e->core);
}

void
dxmt_event_clear(void *handle) {
  struct dxmt_evt *e = as_event(handle);
  if (e)
    event_clear_core(e->core);
}

void
dxmt_event_close(void *handle) {
  struct dxmt_evt *e = as_event(handle);
  if (!e)
    return;
  e->magic = 0;
  core_unref(e->core);
  free(e);
}

int
dxmt_event_dup_fd(void *handle) {
  struct dxmt_evt *e = as_event(handle);
  if (!e)
    return -1;
  struct dxmt_evt_core *c = e->core;
  pthread_mutex_lock(&c->mtx);
  if (c->pipe_r < 0) {
    int fds[2];
    if (pipe(fds) != 0) {
      pthread_mutex_unlock(&c->mtx);
      return -1;
    }
    set_cloexec_nonblock(fds[0]);
    set_cloexec_nonblock(fds[1]);
    c->pipe_r = fds[0];
    c->pipe_w = fds[1];
    if (atomic_load_explicit(&c->signaled, memory_order_acquire))
      pipe_write_token(c->pipe_w);
  }
  int fd = dup(c->pipe_r);
  pthread_mutex_unlock(&c->mtx);
  return fd;
}

dxmt_evt_wait_status
dxmt_event_wait(void *handle, uint64_t timeout_ns) {
  struct dxmt_evt *e = as_event(handle);
  if (!e)
    return DXMT_EVT_WAIT_FAILED;
  struct dxmt_evt_core *c = e->core;

  if (timeout_ns == 0) {
    bool sig = atomic_load_explicit(&c->signaled, memory_order_acquire);
    if (!sig)
      return DXMT_EVT_WAIT_TIMEOUT;
    if (c->manual_reset)
      return DXMT_EVT_WAIT_SIGNALED;
  }

  uint64_t deadline = 0;
  if (timeout_ns != DXMT_EVT_WAIT_INFINITE && timeout_ns != 0)
    deadline = clock_gettime_nsec_np(CLOCK_MONOTONIC) + timeout_ns;

  pthread_mutex_lock(&c->mtx);
  if (atomic_load_explicit(&c->signaled, memory_order_acquire)) {
    if (!c->manual_reset) {
      atomic_store_explicit(&c->signaled, false, memory_order_release);
      if (c->pipe_r >= 0)
        pipe_drain(c->pipe_r);
    }
    pthread_mutex_unlock(&c->mtx);
    return DXMT_EVT_WAIT_SIGNALED;
  }
  if (timeout_ns == 0) {
    pthread_mutex_unlock(&c->mtx);
    return DXMT_EVT_WAIT_TIMEOUT;
  }

  c->waiters++;
  while (!atomic_load_explicit(&c->signaled, memory_order_acquire)) {
    if (timeout_ns == DXMT_EVT_WAIT_INFINITE) {
      int rc = pthread_cond_wait(&c->cond, &c->mtx);
      if (rc != 0 && rc != EINTR) {
        c->waiters--;
        pthread_mutex_unlock(&c->mtx);
        return DXMT_EVT_WAIT_FAILED;
      }
    } else {
      uint64_t now = clock_gettime_nsec_np(CLOCK_MONOTONIC);
      if (now >= deadline) {
        c->waiters--;
        pthread_mutex_unlock(&c->mtx);
        return DXMT_EVT_WAIT_TIMEOUT;
      }
      uint64_t left = deadline - now;
      struct timespec rel = {(time_t)(left / 1000000000ull), (long)(left % 1000000000ull)};
      int rc = pthread_cond_timedwait_relative_np(&c->cond, &c->mtx, &rel);
      if (rc == ETIMEDOUT && !atomic_load_explicit(&c->signaled, memory_order_acquire)) {
        c->waiters--;
        pthread_mutex_unlock(&c->mtx);
        return DXMT_EVT_WAIT_TIMEOUT;
      }
      if (rc != 0 && rc != ETIMEDOUT && rc != EINTR) {
        c->waiters--;
        pthread_mutex_unlock(&c->mtx);
        return DXMT_EVT_WAIT_FAILED;
      }
    }
  }
  c->waiters--;
  if (!c->manual_reset) {
    atomic_store_explicit(&c->signaled, false, memory_order_release);
    if (c->pipe_r >= 0)
      pipe_drain(c->pipe_r);
  }
  pthread_mutex_unlock(&c->mtx);
  return DXMT_EVT_WAIT_SIGNALED;
}

struct dxmt_evt_core *
dxmt_evt_core_retain(void *handle) {
  struct dxmt_evt *e = as_event(handle);
  if (!e)
    return NULL;
  atomic_fetch_add_explicit(&e->core->refs, 1, memory_order_relaxed);
  return e->core;
}

void
dxmt_evt_core_signal_release(struct dxmt_evt_core *core) {
  if (!core)
    return;
  event_signal_core(core);
  core_unref(core);
}
