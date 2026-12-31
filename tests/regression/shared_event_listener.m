// The shared event listener of a command queue, created and destroyed as a device that is released right after its
// creation does: destroy may come before, during or after start. The listener thread must always end, and a notification
// that is still pending must not touch a freed listener.
#import <CoreFoundation/CoreFoundation.h>
#import <Metal/Metal.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <immintrin.h>
#endif
#define WINEMETAL_API
#include "winemetal_thunks.h"

typedef int NTSTATUS;
#define STATUS_SUCCESS 0

static atomic_uint events_set;
NTSTATUS
NtSetEvent(void *handle, void *prev_state) {
  (void)handle, (void)prev_state;
  atomic_fetch_add(&events_set, 1);
  return STATUS_SUCCESS;
}

#include "shared_event_listener.inc"

struct listener_thread {
  obj_handle_t handle;
  atomic_bool ended;
};

static void *
run_listener(void *arg) {
  struct listener_thread *thread = arg;
  struct unixcall_generic_obj_noret params = {thread->handle};
  _SharedEventListener_start(&params);
  atomic_store(&thread->ended, true);
  return NULL;
}

static void
notify_at(id<MTLSharedEvent> event, obj_handle_t listener, uint64_t value) {
  struct unixcall_mtlsharedevent_setevent params = {0};
  params.shared_event = (obj_handle_t)event;
  params.shared_event_listener = listener;
  params.event_handle = (uint64_t)1;
  params.value = value;
  _MTLSharedEvent_setWin32EventAtValue(&params);
}

static bool
wait_until(bool (^done)(void)) {
  for (int i = 0; i < 5000; ++i) {
    if (done())
      return true;
    usleep(1000);
  }
  return false;
}

int
main(void) {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device) {
    puts("no Metal device");
    return 77;
  }
  id<MTLSharedEvent> event = [device newSharedEvent];

  // A notification arrives while the listener runs.
  {
    struct unixcall_generic_obj_ret created;
    _SharedEventListener_create(&created);
    struct listener_thread thread = {created.ret, false};
    struct listener_thread *shared = &thread;
    pthread_t id;
    pthread_create(&id, NULL, run_listener, shared);
    notify_at(event, created.ret, 1);
    event.signaledValue = 1;
    if (!wait_until(^bool { return atomic_load(&events_set) == 1; })) {
      puts("FAIL: the notification did not arrive");
      return 1;
    }
    struct unixcall_generic_obj_noret params = {created.ret};
    _SharedEventListener_destroy(&params);
    if (!wait_until(^bool { return atomic_load(&shared->ended); })) {
      puts("FAIL: the listener thread did not end after a notification");
      return 1;
    }
    pthread_join(id, NULL);
  }

  // destroy races with start.
  for (int i = 0; i < 4000; ++i) {
    struct unixcall_generic_obj_ret created;
    _SharedEventListener_create(&created);
    struct listener_thread thread = {created.ret, false};
    struct listener_thread *shared = &thread;
    if (i % 4 == 3)
      notify_at(event, created.ret, 2 + i);
    pthread_t id;
    pthread_create(&id, NULL, run_listener, shared);
    for (volatile int spin = 0; spin < (i % 64) * 400; ++spin)
      ;
    struct unixcall_generic_obj_noret params = {created.ret};
    _SharedEventListener_destroy(&params);
    if (i % 4 == 3)
      event.signaledValue = 2 + i;
    if (!wait_until(^bool { return atomic_load(&shared->ended); })) {
      printf("FAIL: the listener thread of round %d did not end\n", i);
      return 1;
    }
    pthread_join(id, NULL);
  }
  puts("PASS");
  return 0;
}
