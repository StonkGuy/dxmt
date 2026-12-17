#import <Foundation/Foundation.h>
#include <errno.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdlib.h>
#include <time.h>
#include "sqlite3.h"
#define WINEMETAL_API
#include "../winemetal_thunks.h"

#define CACHE_READER_POOL_SIZE 16
#define CACHE_WRITER_BATCH_SIZE 64
#define CACHE_WRITER_COALESCE_NS (100LL * 1000LL * 1000LL)

@interface CacheReader : NSObject
- (instancetype)initWithPath:(NSString *)path version:(uint64_t)version;
- (dispatch_data_t)get:(NSData *)key;
@end

@interface CacheWriter : NSObject
- (instancetype)initWithPath:(NSString *)path version:(uint64_t)version;
- (void)set:(NSData *)key value:(dispatch_data_t)value;
@end

typedef struct CacheReaderSlot {
  sqlite3 *db;
  sqlite3_stmt *stmt;
  bool in_use;
} CacheReaderSlot;

@interface CacheReader () {
  NSString *_dbPath;
  NSString *_sqlGet;
  CacheReaderSlot _pool[CACHE_READER_POOL_SIZE];
  int _pool_count;
  int _opening_count;
  pthread_mutex_t _pool_lock;
  pthread_cond_t _pool_cond;
  bool _sync_init;
}
@end

static inline NSString *
resolve_cache_dir(NSString *path, bool path_is_file) {
  if (![path hasPrefix:@"/"]) {
    char buf[PATH_MAX];
    size_t len = confstr(_CS_DARWIN_USER_CACHE_DIR, buf, sizeof(buf));

    if (!len) {
      return nil;
    }

    NSString *base = [NSString stringWithUTF8String:buf];
    path = [base stringByAppendingPathComponent:path];
  }
  [[NSFileManager defaultManager] createDirectoryAtPath:path_is_file ? [path stringByDeletingLastPathComponent] : path
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  return path;
}

static bool
open_reader_slot(const char *db_path, const char *sql_get, CacheReaderSlot *slot) {
  sqlite3 *db = NULL;
  sqlite3_stmt *stmt = NULL;
  if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
    if (db) {
      NSLog(@"[CacheReader] Failed to open DB: %s", sqlite3_errmsg(db));
      sqlite3_close(db);
    }
    return false;
  }
  sqlite3_busy_timeout(db, 2000);
  if (sqlite3_prepare_v2(db, sql_get, -1, &stmt, NULL) != SQLITE_OK) {
    NSLog(@"[CacheReader] Failed to prepare SELECT: %s", sqlite3_errmsg(db));
    sqlite3_close(db);
    return false;
  }
  slot->db = db;
  slot->stmt = stmt;
  return true;
}

@implementation CacheReader

- (instancetype)initWithPath:(NSString *)path version:(uint64_t)version {
  if ((self = [super init])) {
    NSString *dbPath = resolve_cache_dir(path, true);
    if (!dbPath) {
      NSLog(@"[CacheReader] Failed to resolve cache path");
      [self release];
      return nil;
    }
    _dbPath = [dbPath retain];
    _sqlGet = [[NSString alloc] initWithFormat:@"SELECT value FROM cache_%llu WHERE key = ?;", version];
    if (!open_reader_slot([_dbPath fileSystemRepresentation], _sqlGet.UTF8String, &_pool[0])) {
      [self release];
      return nil;
    }
    _pool[0].in_use = false;
    _pool_count = 1;
    pthread_mutex_init(&_pool_lock, NULL);
    pthread_cond_init(&_pool_cond, NULL);
    _sync_init = true;
  }
  return self;
}

- (dispatch_data_t)get:(NSData *)key {
  dispatch_data_t result = nil;
  @autoreleasepool {
    int idx = -1;
    bool open_failed = false;
    pthread_mutex_lock(&_pool_lock);
    for (;;) {
      for (int i = 0; i < _pool_count; ++i) {
        if (!_pool[i].in_use && _pool[i].stmt != NULL) {
          _pool[i].in_use = true;
          idx = i;
          break;
        }
      }
      if (idx >= 0)
        break;
      if (!open_failed && (_pool_count + _opening_count) < CACHE_READER_POOL_SIZE) {
        ++_opening_count;
        pthread_mutex_unlock(&_pool_lock);

        CacheReaderSlot opened = {NULL, NULL, false};
        bool ok = open_reader_slot([_dbPath fileSystemRepresentation], _sqlGet.UTF8String, &opened);

        pthread_mutex_lock(&_pool_lock);
        --_opening_count;
        if (ok && _pool_count < CACHE_READER_POOL_SIZE) {
          idx = _pool_count++;
          _pool[idx].db = opened.db;
          _pool[idx].stmt = opened.stmt;
          _pool[idx].in_use = true;
          break;
        }
        if (ok) {
          if (opened.stmt)
            sqlite3_finalize(opened.stmt);
          if (opened.db)
            sqlite3_close(opened.db);
        } else {
          open_failed = true;
        }
        pthread_cond_broadcast(&_pool_cond);
        continue;
      }
      pthread_cond_wait(&_pool_cond, &_pool_lock);
    }
    sqlite3_stmt *stmt = _pool[idx].stmt;
    pthread_mutex_unlock(&_pool_lock);

    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
    sqlite3_bind_blob64(stmt, 1, key.bytes, key.length, SQLITE_STATIC);

    if (sqlite3_step(stmt) == SQLITE_ROW) {
      const void *bytes = sqlite3_column_blob(stmt, 0);
      int len = sqlite3_column_bytes(stmt, 0);
      result = dispatch_data_create(bytes, len, nil, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    }
    sqlite3_reset(stmt);

    pthread_mutex_lock(&_pool_lock);
    _pool[idx].in_use = false;
    pthread_cond_signal(&_pool_cond);
    pthread_mutex_unlock(&_pool_lock);
  }
  return result;
}

- (void)dealloc {
  for (int i = 0; i < _pool_count; ++i) {
    if (_pool[i].stmt)
      sqlite3_finalize(_pool[i].stmt);
    if (_pool[i].db)
      sqlite3_close(_pool[i].db);
  }
  [_sqlGet release];
  [_dbPath release];
  if (_sync_init) {
    pthread_cond_destroy(&_pool_cond);
    pthread_mutex_destroy(&_pool_lock);
  }
  [super dealloc];
}

@end

typedef struct CacheWriteItem {
  NSData *key;
  dispatch_data_t value;
  struct CacheWriteItem *next;
} CacheWriteItem;

@interface CacheWriter () {
  sqlite3 *_db;
  sqlite3_stmt *_stmt;
  pthread_mutex_t _queue_lock;
  pthread_cond_t _queue_cond;
  CacheWriteItem *_head;
  CacheWriteItem *_tail;
  size_t _pending_count;
  bool _stop;
  bool _sync_init;
  bool _thread_started;
  pthread_t _writer_thread;
}
- (void)flushBatchLockedFromThread;
@end

static void
write_one_entry(sqlite3 *db, sqlite3_stmt *stmt, NSData *key, dispatch_data_t value) {
  sqlite3_reset(stmt);
  sqlite3_clear_bindings(stmt);
  sqlite3_bind_blob64(stmt, 1, key.bytes, key.length, SQLITE_STATIC);

  const void *bytes = NULL;
  size_t length = 0;
  dispatch_data_t flat = dispatch_data_create_map(value, &bytes, &length);
  sqlite3_bind_blob64(stmt, 2, bytes, length, SQLITE_STATIC);

  if (sqlite3_step(stmt) != SQLITE_DONE) {
    NSLog(@"[CacheWriter] Failed to insert: %s", sqlite3_errmsg(db));
  }

  dispatch_release(flat);
  sqlite3_reset(stmt);
}

static void *
cache_writer_thread_main(void *arg) {
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
  CacheWriter *writer = (CacheWriter *)arg;
  [writer flushBatchLockedFromThread];
  return NULL;
}

@implementation CacheWriter

- (instancetype)initWithPath:(NSString *)path version:(uint64_t)version {
  if ((self = [super init])) {
    NSString *dbPath = resolve_cache_dir(path, true);
    if (!dbPath) {
      NSLog(@"[CacheWriter] Failed to resolve cache path");
      [self release];
      return nil;
    }

    NSString *lockPath = [dbPath stringByAppendingString:@"-lock"];
    int fd = open([lockPath fileSystemRepresentation], O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
      NSLog(@"[CacheWriter] Failed to open file for locking %@", lockPath);
      [self release];
      return nil;
    }
    flock(fd, LOCK_EX);

    if (sqlite3_open_v2(
            [dbPath fileSystemRepresentation], &_db, //
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL
        ) != SQLITE_OK) {
      NSLog(@"[CacheWriter] Failed to open DB: %s", sqlite3_errmsg(_db));
      sqlite3_close(_db);
      _db = NULL;
      flock(fd, LOCK_UN);
      close(fd);
      [self release];
      return nil;
    }

    sqlite3_exec(_db, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    sqlite3_exec(_db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
    sqlite3_busy_timeout(_db, 5000);

    NSString *tableName = [NSString stringWithFormat:@"cache_%llu", version];
    NSString *sqlCreate = [NSString stringWithFormat:@"CREATE TABLE IF NOT EXISTS %@ ("
                                                      "key BLOB PRIMARY KEY, "
                                                      "value BLOB NOT NULL);",
                                                     tableName];

    char *errMsg = NULL;
    if (sqlite3_exec(_db, sqlCreate.UTF8String, NULL, NULL, &errMsg) != SQLITE_OK) {
      NSLog(@"[CacheWriter] Failed to create table: %s", errMsg);
      sqlite3_free(errMsg);
    }

    flock(fd, LOCK_UN);
    close(fd);

    NSString *sqlSet = [NSString stringWithFormat:@"INSERT OR REPLACE INTO %@ (key, value) VALUES (?, ?);", tableName];
    if (sqlite3_prepare_v2(_db, sqlSet.UTF8String, -1, &_stmt, NULL) != SQLITE_OK) {
      NSLog(@"[CacheWriter] Failed to prepare INSERT: %s", sqlite3_errmsg(_db));
      sqlite3_close(_db);
      _db = NULL;
      [self release];
      return nil;
    }

    pthread_mutex_init(&_queue_lock, NULL);
    pthread_cond_init(&_queue_cond, NULL);
    _sync_init = true;
    if (pthread_create(&_writer_thread, NULL, cache_writer_thread_main, self) == 0) {
      _thread_started = true;
    }
  }
  return self;
}

- (void)flushBatchLockedFromThread {
  for (;;) {
    CacheWriteItem *batch_head = NULL;
    CacheWriteItem *batch_tail = NULL;
    bool stopping = false;

    pthread_mutex_lock(&_queue_lock);
    while (!_stop && _pending_count == 0) {
      pthread_cond_wait(&_queue_cond, &_queue_lock);
    }
    if (!_stop && _pending_count > 0 && _pending_count < CACHE_WRITER_BATCH_SIZE) {
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      ts.tv_nsec += CACHE_WRITER_COALESCE_NS;
      if (ts.tv_nsec >= 1000000000LL) {
        ts.tv_sec += ts.tv_nsec / 1000000000LL;
        ts.tv_nsec %= 1000000000LL;
      }
      while (!_stop && _pending_count < CACHE_WRITER_BATCH_SIZE) {
        int rc = pthread_cond_timedwait(&_queue_cond, &_queue_lock, &ts);
        if (rc == ETIMEDOUT)
          break;
      }
    }
    stopping = _stop;
    size_t popped = 0;
    size_t limit = stopping ? SIZE_MAX : CACHE_WRITER_BATCH_SIZE;
    while (_head && popped < limit) {
      CacheWriteItem *item = _head;
      _head = item->next;
      if (!_head)
        _tail = NULL;
      item->next = NULL;
      if (!batch_tail) {
        batch_head = item;
        batch_tail = item;
      } else {
        batch_tail->next = item;
        batch_tail = item;
      }
      ++popped;
      --_pending_count;
    }
    pthread_mutex_unlock(&_queue_lock);

    if (!batch_head) {
      if (stopping)
        break;
      continue;
    }

    @autoreleasepool {
      bool in_tx = (sqlite3_exec(_db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK);
      for (CacheWriteItem *item = batch_head; item;) {
        CacheWriteItem *next = item->next;
        write_one_entry(_db, _stmt, item->key, item->value);
        [item->key release];
        dispatch_release(item->value);
        free(item);
        item = next;
      }
      if (in_tx) {
        if (sqlite3_exec(_db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
          NSLog(@"[CacheWriter] Failed to commit transaction: %s", sqlite3_errmsg(_db));
          sqlite3_exec(_db, "ROLLBACK;", NULL, NULL, NULL);
        }
      }
    }

    if (stopping) {
      pthread_mutex_lock(&_queue_lock);
      bool empty = (_head == NULL);
      pthread_mutex_unlock(&_queue_lock);
      if (empty)
        break;
    }
  }
}

- (void)set:(NSData *)key value:(dispatch_data_t)value {
  if (!_thread_started) {
    pthread_mutex_lock(&_queue_lock);
    write_one_entry(_db, _stmt, key, value);
    pthread_mutex_unlock(&_queue_lock);
    return;
  }

  CacheWriteItem *item = (CacheWriteItem *)malloc(sizeof(CacheWriteItem));
  if (!item)
    return;
  // _CacheWriter_set wraps transient buffers via initWithBytesNoCopy:... freeWhenDone:false.
  item->key = [[NSData alloc] initWithBytes:key.bytes length:key.length];
  item->value = value;
  dispatch_retain(item->value);
  item->next = NULL;

  pthread_mutex_lock(&_queue_lock);
  if (_tail) {
    _tail->next = item;
    _tail = item;
  } else {
    _head = item;
    _tail = item;
  }
  ++_pending_count;
  if (_pending_count == 1 || _pending_count >= CACHE_WRITER_BATCH_SIZE)
    pthread_cond_signal(&_queue_cond);
  pthread_mutex_unlock(&_queue_lock);
}

- (void)dealloc {
  if (_thread_started) {
    pthread_mutex_lock(&_queue_lock);
    _stop = true;
    pthread_cond_signal(&_queue_cond);
    pthread_mutex_unlock(&_queue_lock);
    pthread_join(_writer_thread, NULL);
  }
  while (_head) {
    CacheWriteItem *next = _head->next;
    [_head->key release];
    dispatch_release(_head->value);
    free(_head);
    _head = next;
  }
  if (_sync_init) {
    pthread_cond_destroy(&_queue_cond);
    pthread_mutex_destroy(&_queue_lock);
  }
  if (_stmt)
    sqlite3_finalize(_stmt);
  if (_db)
    sqlite3_close(_db);
  [super dealloc];
}

@end

int
_CacheReader_alloc_init(void *obj) {
  @autoreleasepool {
    struct unixcall_cache_alloc_init *params = obj;
    NSString *path = [[NSString alloc] initWithCString:params->path.ptr encoding:NSUTF8StringEncoding];
    params->ret_cache = (obj_handle_t)[[CacheReader alloc] initWithPath:path version:params->version];
    [path release];
    return 0;
  }
}

int
_CacheReader_get(void *obj) {
  @autoreleasepool {
    struct unixcall_cache_get *params = obj;
    NSData *key =
        [[NSData alloc] initWithBytesNoCopy:(void *)params->key.ptr length:params->key_length freeWhenDone:false];
    CacheReader *reader = (CacheReader *)params->cache;
    params->ret_data = (obj_handle_t)[reader get:key];
    [key release];
    return 0;
  }
}

int
_CacheWriter_alloc_init(void *obj) {
  @autoreleasepool {
    struct unixcall_cache_alloc_init *params = obj;
    NSString *path = [[NSString alloc] initWithCString:params->path.ptr encoding:NSUTF8StringEncoding];
    params->ret_cache = (obj_handle_t)[[CacheWriter alloc] initWithPath:path version:params->version];
    [path release];
    return 0;
  }
}

int
_CacheWriter_set(void *obj) {
  @autoreleasepool {
    struct unixcall_cache_set *params = obj;
    NSData *key =
        [[NSData alloc] initWithBytesNoCopy:(void *)params->key.ptr length:params->key_length freeWhenDone:false];
    CacheWriter *writer = (CacheWriter *)params->cache;
    [writer set:key value:(dispatch_data_t)params->value_data];
    [key release];
    return 0;
  }
}

#ifndef DXMT_NO_PRIVATE_API

extern void MTLSetShaderCachePath(NSString* path);
extern NSString* MTLGetShaderCachePath();

int
_WMTSetMetalShaderCachePath(void *obj) {
  @autoreleasepool {
    struct unixcall_setmetalcachepath *params = obj;
    NSString *path = [[NSString alloc] initWithCString:params->path.ptr encoding:NSUTF8StringEncoding];
    NSString *resolved_path = resolve_cache_dir(path, false);
    MTLSetShaderCachePath(resolved_path);
    params->ret_success = [MTLGetShaderCachePath() isEqualToString:resolved_path];
    [path release];
    return 0;
  }
}

#else

int
_WMTSetMetalShaderCachePath(void *obj) {
  struct unixcall_setmetalcachepath *params = obj;
  params->ret_success = 0;
  return 0;
}

#endif
