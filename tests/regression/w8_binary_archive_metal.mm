#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <objc/runtime.h>
#include <os/lock.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "../../src/winemetal/winemetal_thunks.h"

static dispatch_queue_t
test_binary_archive_queue(void) {
  static dispatch_queue_t queue = NULL;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    dispatch_queue_attr_t attr =
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
    queue = dispatch_queue_create("dxmt.test.binary_archive", attr);
  });
  return queue;
}

static char kTestDirtyKey;
static char kTestStateKey;
static std::atomic<unsigned> g_test_pending_adds{0};
static dispatch_group_t g_test_serialize_group = NULL;

static inline void
test_mark_dirty(id archive) {
  objc_setAssociatedObject(archive, &kTestDirtyKey, @YES, OBJC_ASSOCIATION_RETAIN);
}

static inline bool
test_is_dirty(id archive) {
  return objc_getAssociatedObject(archive, &kTestDirtyKey) != nil;
}

static inline void
test_clear_dirty(id archive) {
  objc_setAssociatedObject(archive, &kTestDirtyKey, nil, OBJC_ASSOCIATION_RETAIN);
}

@interface TestBinaryArchiveSerializeState : NSObject {
@public
  os_unfair_lock lock;
  bool in_flight;
  bool reschedule;
  NSString *pending_path;
}
@end

@implementation TestBinaryArchiveSerializeState

- (instancetype)init {
  self = [super init];
  if (self) {
    lock = OS_UNFAIR_LOCK_INIT;
    in_flight = false;
    reschedule = false;
    pending_path = nil;
  }
  return self;
}

- (void)dealloc {
  [pending_path release];
  [super dealloc];
}

@end

static TestBinaryArchiveSerializeState *
test_archive_state(id archive) {
  if (!archive)
    return nil;
  TestBinaryArchiveSerializeState *st = objc_getAssociatedObject(archive, &kTestStateKey);
  if (st)
    return st;
  static os_unfair_lock init_lock = OS_UNFAIR_LOCK_INIT;
  os_unfair_lock_lock(&init_lock);
  st = objc_getAssociatedObject(archive, &kTestStateKey);
  if (!st) {
    st = [[TestBinaryArchiveSerializeState alloc] init];
    objc_setAssociatedObject(archive, &kTestStateKey, st, OBJC_ASSOCIATION_RETAIN);
    [st release];
  }
  os_unfair_lock_unlock(&init_lock);
  return st;
}

static dispatch_group_t test_get_serialize_group(void);

static void
test_drain(void) {
  dispatch_group_wait(test_get_serialize_group(), DISPATCH_TIME_FOREVER);
}

static dispatch_group_t
test_get_serialize_group(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    g_test_serialize_group = dispatch_group_create();
  });
  return g_test_serialize_group;
}

@protocol TestSerializableArchive
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error;
@end

static void
test_run_serialize(id<TestSerializableArchive> archive, TestBinaryArchiveSerializeState *st) {
  static std::atomic<uint64_t> tmp_seq{0};

  @autoreleasepool {
    dispatch_group_t group = test_get_serialize_group();

    os_unfair_lock_lock(&st->lock);
    NSString *path = [st->pending_path retain];
    os_unfair_lock_unlock(&st->lock);

    if (path && test_is_dirty(archive)) {
      test_clear_dirty(archive);
      uint64_t seq = tmp_seq.fetch_add(1, std::memory_order_relaxed);
      NSString *tmp_path =
          [NSString stringWithFormat:@"%@.tmp.%d.%llu", path, (int)getpid(), (unsigned long long)seq];
      NSURL *tmp_url = [[NSURL alloc] initFileURLWithPath:tmp_path];
      NSError *err = NULL;
      BOOL ok = [archive serializeToURL:tmp_url error:&err];
      if (ok) {
        if (rename([tmp_path fileSystemRepresentation], [path fileSystemRepresentation]) != 0) {
          unlink([tmp_path fileSystemRepresentation]);
          test_mark_dirty(archive);
        }
      } else {
        unlink([tmp_path fileSystemRepresentation]);
        test_mark_dirty(archive);
      }
      [tmp_url release];
    }
    [path release];

    bool should_resched = false;
    os_unfair_lock_lock(&st->lock);
    if (st->reschedule) {
      st->reschedule = false;
      should_resched = true;
    } else {
      st->in_flight = false;
    }
    os_unfair_lock_unlock(&st->lock);

    if (should_resched) {
      dispatch_async(test_binary_archive_queue(), ^{
        test_run_serialize(archive, st);
      });
      return;
    }

    [(id)archive release];
    [st release];
    dispatch_group_leave(group);
  }
}

static void
test_serialize_call(id archive, const char *path_cstr) {
  @autoreleasepool {
    if (path_cstr == nullptr) {
      test_drain();
      return;
    }
    if (!archive)
      return;
    if (g_test_pending_adds.load(std::memory_order_acquire) == 0 && !test_is_dirty(archive))
      return;
    dispatch_group_t group = test_get_serialize_group();
    dispatch_group_enter(group);
    TestBinaryArchiveSerializeState *st = test_archive_state(archive);
    NSString *path_copy = [[NSString stringWithUTF8String:path_cstr] copy];
    NSString *old_path = nil;
    bool should_dispatch = false;
    os_unfair_lock_lock(&st->lock);
    old_path = st->pending_path;
    st->pending_path = path_copy;
    if (!st->in_flight) {
      st->in_flight = true;
      should_dispatch = true;
    } else {
      st->reschedule = true;
    }
    os_unfair_lock_unlock(&st->lock);
    [old_path release];

    if (should_dispatch) {
      [archive retain];
      [st retain];
      dispatch_async(test_binary_archive_queue(), ^{
        test_run_serialize(archive, st);
      });
    } else {
      dispatch_group_leave(group);
    }
  }
}

@interface MockSlowBinaryArchive : NSObject <TestSerializableArchive> {
@public
  std::atomic<int> call_count;
  std::atomic<int> version;
  std::atomic<bool> fail_next;
  useconds_t delay_us;
}
@end

@implementation MockSlowBinaryArchive

- (instancetype)init {
  self = [super init];
  if (self) {
    call_count.store(0);
    version.store(0);
    fail_next.store(false);
    delay_us = 25000;
  }
  return self;
}

- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
  call_count.fetch_add(1);
  int v = version.load(std::memory_order_acquire);
  usleep(delay_us);
  if (fail_next.exchange(false)) {
    if (error)
      *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:EIO userInfo:nil];
    return NO;
  }
  NSString *payload = [NSString stringWithFormat:@"v%d", v];
  return [payload writeToURL:url atomically:NO encoding:NSUTF8StringEncoding error:error];
}

@end

int
main() {
  @autoreleasepool {
    // 1. Verify WMTConstMemoryPointer passes nullptr cleanly.
    struct unixcall_mtlbinaryarchive_serialize params{};
    params.archive = 0x1234;
    WMT_MEMPTR_SET(params.url, nullptr);
    assert(params.url.ptr == nullptr);

    NSString *tmp_dir = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"dxmt_w8_ba_%d", (int)getpid()]];
    [[NSFileManager defaultManager] createDirectoryAtPath:tmp_dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    NSString *mock_path = [tmp_dir stringByAppendingPathComponent:@"mock.mtlarc"];

    // 1b. nullptr drain before any serialize returns immediately.
    test_serialize_call(nil, nullptr);

    // 2. Coalesced async serialize + drain barrier + error re-marking dirty.
    MockSlowBinaryArchive *mock = [[MockSlowBinaryArchive alloc] init];
    mock->version.store(1);
    test_mark_dirty(mock);

    // Enqueue 10 rapid serialize requests while first serialize sleeps 25ms.
    for (int i = 1; i <= 10; ++i) {
      mock->version.store(i, std::memory_order_release);
      if (i > 1) {
        dispatch_group_t grp = test_get_serialize_group();
        g_test_pending_adds.fetch_add(1, std::memory_order_acq_rel);
        dispatch_group_enter(grp);
        dispatch_async(test_binary_archive_queue(), ^{
          test_mark_dirty(mock);
          g_test_pending_adds.fetch_sub(1, std::memory_order_acq_rel);
          dispatch_group_leave(grp);
        });
      }
      test_serialize_call(mock, [mock_path fileSystemRepresentation]);
    }
    // Caller did NOT stall for 10 * 25ms = 250ms; now drain synchronously via nullptr path.
    test_serialize_call(mock, nullptr);

    assert(mock->call_count.load() >= 1 && mock->call_count.load() <= 6);
    NSError *read_err = nil;
    NSString *contents = [NSString stringWithContentsOfFile:mock_path encoding:NSUTF8StringEncoding error:&read_err];
    assert([contents isEqualToString:@"v10"]);
    assert(!test_is_dirty(mock));

    // 2b. Post-add serialize while an earlier serialize is already running must never be swallowed.
    mock->delay_us = 20000;
    mock->version.store(20, std::memory_order_release);
    test_mark_dirty(mock);
    test_serialize_call(mock, [mock_path fileSystemRepresentation]);
    {
      dispatch_group_t grp = test_get_serialize_group();
      g_test_pending_adds.fetch_add(1, std::memory_order_acq_rel);
      dispatch_group_enter(grp);
      dispatch_async(test_binary_archive_queue(), ^{
        mock->version.store(21, std::memory_order_release);
        test_mark_dirty(mock);
        g_test_pending_adds.fetch_sub(1, std::memory_order_acq_rel);
        dispatch_group_leave(grp);
      });
    }
    test_serialize_call(mock, [mock_path fileSystemRepresentation]);
    test_serialize_call(mock, nullptr);
    contents = [NSString stringWithContentsOfFile:mock_path encoding:NSUTF8StringEncoding error:&read_err];
    assert([contents isEqualToString:@"v21"]);
    assert(!test_is_dirty(mock));

    // 2c. Concurrent producer stress test.
    mock->delay_us = 1000;
    std::atomic<int> latest_ver{100};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&]() {
        for (int k = 0; k < 25; ++k) {
          int v = latest_ver.fetch_add(1, std::memory_order_acq_rel) + 1;
          dispatch_group_t grp = test_get_serialize_group();
          g_test_pending_adds.fetch_add(1, std::memory_order_acq_rel);
          dispatch_group_enter(grp);
          dispatch_async(test_binary_archive_queue(), ^{
            int cur = mock->version.load(std::memory_order_acquire);
            while (v > cur && !mock->version.compare_exchange_weak(cur, v, std::memory_order_acq_rel)) {
            }
            test_mark_dirty(mock);
            g_test_pending_adds.fetch_sub(1, std::memory_order_acq_rel);
            dispatch_group_leave(grp);
          });
          test_serialize_call(mock, [mock_path fileSystemRepresentation]);
          if (k % 8 == 7)
            test_serialize_call(mock, nullptr);
        }
      });
    }
    for (auto &th : threads)
      th.join();
    test_serialize_call(mock, nullptr);
    assert(!test_is_dirty(mock));
    NSString *expected_final = [NSString stringWithFormat:@"v%d", latest_ver.load()];
    contents = [NSString stringWithContentsOfFile:mock_path encoding:NSUTF8StringEncoding error:&read_err];
    assert([contents isEqualToString:expected_final]);

    // Error re-marks dirty so a subsequent serialize retries.
    mock->fail_next.store(true);
    mock->version.store(11);
    test_mark_dirty(mock);
    test_serialize_call(mock, [mock_path fileSystemRepresentation]);
    test_serialize_call(mock, nullptr);
    assert(test_is_dirty(mock));

    test_serialize_call(mock, [mock_path fileSystemRepresentation]);
    test_serialize_call(mock, nullptr);
    contents = [NSString stringWithContentsOfFile:mock_path encoding:NSUTF8StringEncoding error:&read_err];
    assert([contents isEqualToString:@"v11"]);
    assert(!test_is_dirty(mock));

    [mock release];

    // 3. Real MTLBinaryArchive smoke test (with an actual pipeline function added).
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    if (dev) {
      MTLBinaryArchiveDescriptor *desc = [[MTLBinaryArchiveDescriptor alloc] init];
      NSError *err = nil;
      id<MTLBinaryArchive> ba = [dev newBinaryArchiveWithDescriptor:desc error:&err];
      [desc release];
      if (ba) {
        id<MTLLibrary> lib = [dev newLibraryWithSource:@"kernel void k(device uint *p [[buffer(0)]]) { p[0] = 1; }"
                                               options:nil
                                                 error:&err];
        if (lib) {
          id<MTLFunction> fn = [lib newFunctionWithName:@"k"];
          MTLComputePipelineDescriptor *cp_desc = [[MTLComputePipelineDescriptor alloc] init];
          cp_desc.computeFunction = fn;
          [ba addComputePipelineFunctionsWithDescriptor:cp_desc error:&err];
          [cp_desc release];
          [fn release];
          [lib release];
        }
        NSString *real_path = [tmp_dir stringByAppendingPathComponent:@"real.mtlarc"];
        test_mark_dirty(ba);
        test_serialize_call(ba, [real_path fileSystemRepresentation]);
        test_serialize_call(ba, nullptr);
        assert([[NSFileManager defaultManager] fileExistsAtPath:real_path]);
        assert(!test_is_dirty(ba));
        [ba release];
      }
      [dev release];
    }

    [[NSFileManager defaultManager] removeItemAtPath:tmp_dir error:nil];
  }
  std::puts("w8-binary-archive-metal: ok");
  return 0;
}
