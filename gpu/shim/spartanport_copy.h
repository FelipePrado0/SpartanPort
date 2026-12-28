// spartanport: parallel copies of guest memory. Streaming a new area uploads 50-400 MB of textures
// and buffers per frame; copied on one thread that is tens of milliseconds (stutter).
#pragma once
#include <cstddef>
#include <functional>

namespace SpartanCopy {

/// Runs `task(i)` for every i in [0, count) on the copy threads and the caller; returns when
/// all are done. Runs inline when count is 1, the pool is disabled, or when called from a copy
/// thread (no nesting).
void ParallelFor(std::size_t count, const std::function<void(std::size_t)>& task);

/// True when ParallelFor would split work (more than one thread available).
bool Enabled();

/// Starts `task` on a copy thread now (inline when the pool is disabled). Tasks run in any
/// order and concurrently.
void Async(std::function<void()> task);

/// A small copy for QueueCopy(): `run(item)` does the work on a copy thread.
struct Item {
    void (*run)(const Item&);
    void* context;
    unsigned long long source, destination, size, extra;
};

/// Queues a small copy in the calling thread's batch; the batch is started with Async() once it
/// holds about 512 KiB or 256 items, or by FlushBatch()/WaitAsync(). One wakeup per batch
/// instead of one per copy (thousands of constant buffer copies per frame).
void QueueCopy(const Item& item);

/// Starts the calling thread's batch.
void FlushBatch();

/// A thread's batch of queued copies.
struct Batch;

/// The calling thread's batch, for MoveBatch().
Batch* ThreadBatch();

/// Moves the copies queued in `from` to `to` (started when full, as in QueueCopy). Two threads
/// that record in turns hand their pending copies over with the recording: WaitAsync() runs the
/// caller's batch only, and a submission must not leave copies in the other thread's. Only while
/// neither owner can queue.
void MoveBatch(Batch& from, Batch& to);

/// Starts the calling thread's batch, then waits until every task passed to Async() so far
/// has finished.
void WaitAsync();

/// Starts the calling thread's batch and runs `callback` once every task passed to Async() so
/// far has finished (at once when none is pending), on whichever thread finishes last.
/// Callbacks run in the order they were registered.
void AfterCopies(std::function<void()> callback);

/// Times a thread yielded while waiting for copies (diagnostics, #209).
unsigned long long Yields();

/// SPARTAN_DIAG_COPIES=1, or a list of guest ranges in hex ("1029870000-10298b0000,..."): follows
/// the small guest copies from the upload that queues them to the submission that reads their
/// staging ("Copy diag:" lines). A submission that leaves copies in another thread's batch lets
/// the GPU read staging the guest bytes never reached. Off: every call returns at once.
bool DiagOn();
/// True when [address, address + size) meets a listed range.
bool DiagWatched(unsigned long long address, unsigned long long size);
/// Orders the lines of different threads.
unsigned long long DiagSeq();
/// A small number for the calling thread; its name is printed the first time.
unsigned DiagThread();
/// Copies sitting in thread batches, not yet handed to the copy threads (0 with the diagnosis off).
long long DiagBatched();

} // namespace SpartanCopy
