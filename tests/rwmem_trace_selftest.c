#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../rwMem/include/rwmem_uapi.h"

#define WORKER_COUNT 3
#define CALLS_PER_THREAD 3
#define PARTICIPANT_COUNT (WORKER_COUNT + 1)
#define EXPECTED_EVENTS (PARTICIPANT_COUNT * CALLS_PER_THREAD)

static atomic_int ready_count;
static atomic_int start_flag;

__attribute__((noinline))
static uint64_t trace_target(uint64_t value)
{
	__asm__ volatile("" : "+r"(value));
	return value + 1;
}

static uint64_t (*volatile target_fn)(uint64_t) = trace_target;

struct worker_args {
	unsigned int index;
	uint64_t results[CALLS_PER_THREAD];
};

static uint64_t expected_value(unsigned int index, unsigned int call)
{
	return UINT64_C(0x1234567800000000) +
	       (uint64_t)index * UINT64_C(0x100) + call;
}

static void *worker_main(void *opaque)
{
	struct worker_args *args = opaque;
	unsigned int call;

	atomic_fetch_add_explicit(&ready_count, 1, memory_order_release);
	while (!atomic_load_explicit(&start_flag, memory_order_acquire))
		sched_yield();
	for (call = 0; call < CALLS_PER_THREAD; call++)
		args->results[call] = target_fn(expected_value(args->index, call));
	return NULL;
}

int main(void)
{
	struct rwmem_trace_record records[32];
	struct rwmem_trace_read_batch batch;
	struct rwmem_tracepoint tracepoint;
	struct worker_args args[WORKER_COUNT];
	pthread_t workers[WORKER_COUNT];
	uint64_t main_results[CALLS_PER_THREAD];
	uint64_t target_addr = (uint64_t)(uintptr_t)trace_target;
	unsigned char seen[PARTICIPANT_COUNT][CALLS_PER_THREAD] = { 0 };
	unsigned int matched = 0;
	unsigned int index;
	unsigned int call;
	int fd;
	int i;

	for (index = 0; index < WORKER_COUNT; index++) {
		args[index].index = index;
		if (pthread_create(&workers[index], NULL, worker_main,
				   &args[index]) != 0) {
			perror("pthread_create");
			return 1;
		}
	}
	while (atomic_load_explicit(&ready_count, memory_order_acquire) !=
	       WORKER_COUNT)
		sched_yield();

	fd = open(RWMEM_DEVICE_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror("open " RWMEM_DEVICE_PATH);
		return 1;
	}

	memset(&tracepoint, 0, sizeof(tracepoint));
	tracepoint.abi_version = RWMEM_TRACE_ABI_VERSION;
	tracepoint.struct_size = sizeof(tracepoint);
	tracepoint.pid = getpid();
	tracepoint.addr = target_addr;
	if (ioctl(fd, RWMEM_IOCTL_TRACE_ADD, &tracepoint) < 0) {
		perror("RWMEM_IOCTL_TRACE_ADD");
		close(fd);
		return 1;
	}

	atomic_store_explicit(&start_flag, 1, memory_order_release);
	for (call = 0; call < CALLS_PER_THREAD; call++) {
		main_results[call] =
			target_fn(expected_value(WORKER_COUNT, call));
	}
	for (index = 0; index < WORKER_COUNT; index++)
		pthread_join(workers[index], NULL);

	memset(records, 0, sizeof(records));
	memset(&batch, 0, sizeof(batch));
	batch.abi_version = RWMEM_TRACE_ABI_VERSION;
	batch.struct_size = sizeof(batch);
	batch.records_addr = (uint64_t)(uintptr_t)records;
	batch.capacity = sizeof(records) / sizeof(records[0]);
	if (ioctl(fd, RWMEM_IOCTL_TRACE_READ_BATCH, &batch) < 0) {
		perror("RWMEM_IOCTL_TRACE_READ_BATCH");
		goto fail_remove;
	}

	for (i = 0; i < (int)batch.count; i++) {
		if (records[i].pc != target_addr)
			continue;
		for (index = 0; index < PARTICIPANT_COUNT; index++) {
			for (call = 0; call < CALLS_PER_THREAD; call++) {
				if (records[i].regs[0] !=
				    expected_value(index, call))
					continue;
				if (!seen[index][call]) {
					seen[index][call] = 1;
					matched++;
				}
			}
		}
	}

	for (index = 0; index < WORKER_COUNT; index++) {
		for (call = 0; call < CALLS_PER_THREAD; call++) {
			if (args[index].results[call] !=
			    expected_value(index, call) + 1)
				goto fail_remove;
		}
	}
	for (call = 0; call < CALLS_PER_THREAD; call++) {
		if (main_results[call] !=
		    expected_value(WORKER_COUNT, call) + 1)
			goto fail_remove;
	}

	if (matched != EXPECTED_EVENTS ||
	    tracepoint.registered_threads < PARTICIPANT_COUNT) {
		fprintf(stderr,
			"trace mismatch: registered=%u records=%u matched=%u lost=%u\n",
			tracepoint.registered_threads, batch.count, matched,
			batch.lost);
		goto fail_remove;
	}

	if (ioctl(fd, RWMEM_IOCTL_TRACE_REMOVE, &tracepoint) < 0) {
		perror("RWMEM_IOCTL_TRACE_REMOVE");
		close(fd);
		return 1;
	}
	printf("trace ok: registered=%u events=%u threads=%u\n",
	       tracepoint.registered_threads, matched, PARTICIPANT_COUNT);
	close(fd);
	return 0;

fail_remove:
	if (ioctl(fd, RWMEM_IOCTL_TRACE_REMOVE, &tracepoint) < 0)
		perror("RWMEM_IOCTL_TRACE_REMOVE");
	close(fd);
	return 1;
}
