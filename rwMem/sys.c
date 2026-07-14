#include "sys.h"
#include "api_proxy.h"
#include "linux/hw_breakpoint.h"
#include "linux/kallsyms.h"
#include "linux/kprobes.h"
#include "linux/ktime.h"
#include "linux/limits.h"
#include "linux/mutex.h"
#include "linux/pid.h"
#include "linux/perf_event.h"
#include "linux/printk.h"
#include "linux/rculist.h"
#include "linux/refcount.h"
#include "linux/sched/signal.h"
#include "linux/slab.h"
#include "linux/string.h"
#include "linux/version.h"
#include "linux/vmalloc.h"
#include "linux/err.h"
#include <asm/debug-monitors.h>
#include <asm/processor.h>
#include <asm/ptrace.h>
#include "phy_mem.h"

#ifndef SSIZE_MAX
#define SSIZE_MAX ((ssize_t)(SIZE_MAX >> 1))
#endif

struct rwmem_session;

struct rwmem_trace_node {
	struct list_head node;
	struct list_head step_node;
	struct rwmem_session *session;
	struct task_struct *task;
	struct perf_event *event;
	refcount_t refs;
	atomic_t step_active;
	bool deleted;
	rwmem_u64 id;
	rwmem_u64 addr;
	pid_t pid;
	pid_t tid;
};

struct rwmem_session {
	struct mutex lock;
	struct list_head breakpoints;
	rwmem_u64 next_bp_id;

	spinlock_t trace_lock;
	struct mutex trace_read_lock;
	struct rwmem_trace_record *traces;
	struct rwmem_trace_record *read_buffer;
	rwmem_u32 trace_head;
	rwmem_u32 trace_tail;
	rwmem_u32 trace_count;
	rwmem_u32 trace_lost;
	rwmem_u64 next_trace_seq;
};

typedef void (*rwmem_user_step_fn)(struct task_struct *task);
typedef void (*rwmem_step_hook_fn)(struct step_hook *hook);
typedef unsigned long (*rwmem_kallsyms_lookup_name_fn)(const char *name);
typedef struct perf_event *(*rwmem_register_hw_breakpoint_fn_t)(
	struct perf_event_attr *attr, perf_overflow_handler_t triggered,
	void *context, struct task_struct *task);
typedef void (*rwmem_unregister_hw_breakpoint_fn_t)(
	struct perf_event *event);

static rwmem_user_step_fn rwmem_user_enable_single_step_fn;
static rwmem_user_step_fn rwmem_user_disable_single_step_fn;
static rwmem_step_hook_fn rwmem_register_step_hook_fn;
static rwmem_step_hook_fn rwmem_unregister_step_hook_fn;
static rwmem_register_hw_breakpoint_fn_t rwmem_register_hw_breakpoint;
static rwmem_unregister_hw_breakpoint_fn_t rwmem_unregister_hw_breakpoint;
static LIST_HEAD(rwmem_stepping_breakpoints);
static DEFINE_SPINLOCK(rwmem_step_lock);

static unsigned long rwmem_lookup_symbol(const char *name)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 7, 0)
	static rwmem_kallsyms_lookup_name_fn lookup_name;
	struct kprobe probe = {
		.symbol_name = "kallsyms_lookup_name",
	};
	int ret;

	if (!lookup_name) {
		ret = register_kprobe(&probe);
		if (ret)
			return 0;
		lookup_name = (rwmem_kallsyms_lookup_name_fn)probe.addr;
		unregister_kprobe(&probe);
	}
	return lookup_name(name);
#else
	return kallsyms_lookup_name(name);
#endif
}

static void rwmem_trace_bp_put(struct rwmem_trace_node *bp)
{
	if (refcount_dec_and_test(&bp->refs)) {
		if (bp->task)
			put_task_struct(bp->task);
		kfree(bp);
	}
}

static void rwmem_disable_single_step(struct task_struct *task)
{
	struct pt_regs *regs;

	if (!task)
		return;
	rwmem_user_disable_single_step_fn(task);
	regs = task_pt_regs(task);
	if (regs)
		regs->pstate &= ~DBG_SPSR_SS;
}

static void rwmem_enable_single_step(struct task_struct *task)
{
	struct pt_regs *regs;

	if (!task)
		return;
	rwmem_disable_single_step(task);
	rwmem_user_enable_single_step_fn(task);
	regs = task_pt_regs(task);
	if (regs)
		regs->pstate |= DBG_SPSR_SS;
}

static bool rwmem_trace_step_begin(struct rwmem_trace_node *bp)
{
	unsigned long flags;
	bool queued = false;

	if (!bp || READ_ONCE(bp->deleted) || !bp->event)
		return false;

	refcount_inc(&bp->refs);
	perf_event_disable(bp->event);
	spin_lock_irqsave(&rwmem_step_lock, flags);
	if (!bp->deleted && atomic_read(&bp->step_active) == 0 &&
	    list_empty(&bp->step_node)) {
		atomic_set(&bp->step_active, 1);
		refcount_inc(&bp->refs);
		list_add_tail(&bp->step_node, &rwmem_stepping_breakpoints);
		queued = true;
	}
	spin_unlock_irqrestore(&rwmem_step_lock, flags);

	if (queued)
		rwmem_enable_single_step(current);
	else if (!READ_ONCE(bp->deleted) && bp->event)
		perf_event_enable(bp->event);
	rwmem_trace_bp_put(bp);
	return queued;
}

static int rwmem_trace_step_handler(
	struct pt_regs *regs,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 0, 0)
	unsigned long esr)
#else
	unsigned int esr)
#endif
{
	struct rwmem_trace_node *bp;
	struct rwmem_trace_node *tmp;
	LIST_HEAD(pending);
	unsigned long flags;
	pid_t tid;

	(void)esr;
	if (!user_mode(regs))
		return DBG_HOOK_ERROR;

	tid = task_pid_nr(current);
	spin_lock_irqsave(&rwmem_step_lock, flags);
	list_for_each_entry_safe(bp, tmp, &rwmem_stepping_breakpoints,
				 step_node) {
		if (bp->tid != tid)
			continue;
		list_move_tail(&bp->step_node, &pending);
		atomic_set(&bp->step_active, 0);
	}
	spin_unlock_irqrestore(&rwmem_step_lock, flags);
	if (list_empty(&pending))
		return DBG_HOOK_ERROR;

	rwmem_disable_single_step(current);
	list_for_each_entry_safe(bp, tmp, &pending, step_node) {
		list_del_init(&bp->step_node);
		if (!READ_ONCE(bp->deleted) && bp->event)
			perf_event_enable(bp->event);
		rwmem_trace_bp_put(bp);
	}
	return DBG_HOOK_HANDLED;
}

static struct step_hook rwmem_trace_step_hook = {
	.fn = rwmem_trace_step_handler,
};

static void rwmem_trace_cancel_step(struct rwmem_trace_node *bp)
{
	struct rwmem_trace_node *candidate;
	unsigned long flags;
	bool drop_ref = false;
	bool keep_single_step = false;

	spin_lock_irqsave(&rwmem_step_lock, flags);
	if (atomic_read(&bp->step_active) != 0 &&
	    !list_empty(&bp->step_node)) {
		list_del_init(&bp->step_node);
		atomic_set(&bp->step_active, 0);
		drop_ref = true;
		list_for_each_entry(candidate, &rwmem_stepping_breakpoints,
				    step_node) {
			if (candidate->tid == bp->tid) {
				keep_single_step = true;
				break;
			}
		}
	}
	spin_unlock_irqrestore(&rwmem_step_lock, flags);

	if (drop_ref && !keep_single_step)
		rwmem_disable_single_step(bp->task);
	if (drop_ref)
		rwmem_trace_bp_put(bp);
}

static struct task_struct *rwmem_task_from_pid(pid_t pid)
{
	struct pid *pid_ref;
	struct task_struct *task;

	if (pid <= 0)
		return NULL;

	pid_ref = find_get_pid(pid);
	if (!pid_ref)
		return NULL;
	task = get_pid_task(pid_ref, PIDTYPE_PID);
	put_pid(pid_ref);
	return task;
}

static int rwmem_collect_process_threads(pid_t pid,
					 struct task_struct ***out_tasks,
					 rwmem_u32 *out_count)
{
	struct task_struct *leader;
	struct task_struct *task;
	struct task_struct **tasks;
	rwmem_u32 count = 1;
	rwmem_u32 stored = 0;

	if (!out_tasks || !out_count || pid <= 0)
		return -EINVAL;

	*out_tasks = NULL;
	*out_count = 0;
	leader = rwmem_task_from_pid(pid);
	if (!leader)
		return -ESRCH;
	if (task_tgid_nr(leader) != pid) {
		put_task_struct(leader);
		return -EPERM;
	}

	rcu_read_lock();
	for_each_thread(leader, task) {
		if (task != leader && task_tgid_nr(task) == pid)
			count++;
	}
	rcu_read_unlock();

	tasks = kcalloc(count, sizeof(*tasks), GFP_KERNEL);
	if (!tasks) {
		put_task_struct(leader);
		return -ENOMEM;
	}

	get_task_struct(leader);
	tasks[stored++] = leader;
	rcu_read_lock();
	for_each_thread(leader, task) {
		if (stored >= count)
			break;
		if (task == leader || task_tgid_nr(task) != pid)
			continue;
		get_task_struct(task);
		tasks[stored++] = task;
	}
	rcu_read_unlock();
	put_task_struct(leader);

	*out_tasks = tasks;
	*out_count = stored;
	return 0;
}

static int rwmem_trace_prepare_buffers(struct rwmem_session *session)
{
	struct rwmem_trace_record *traces;
	struct rwmem_trace_record *read_buffer;

	mutex_lock(&session->lock);
	if (session->traces) {
		mutex_unlock(&session->lock);
		return 0;
	}

	traces = vzalloc((size_t)RWMEM_TRACE_QUEUE_LEN * sizeof(*traces));
	if (!traces) {
		mutex_unlock(&session->lock);
		return -ENOMEM;
	}

	read_buffer = vzalloc((size_t)RWMEM_TRACE_READ_BATCH_MAX *
			      sizeof(*read_buffer));
	if (!read_buffer) {
		vfree(traces);
		mutex_unlock(&session->lock);
		return -ENOMEM;
	}

	session->traces = traces;
	session->read_buffer = read_buffer;
	mutex_unlock(&session->lock);
	return 0;
}

static void rwmem_trace_queue_hit(struct rwmem_trace_node *bp,
				  struct pt_regs *regs)
{
	struct rwmem_session *session;
	struct rwmem_trace_record *record;
	unsigned long flags;
	rwmem_u32 i;

	if (!bp || !regs || !user_mode(regs))
		return;

	session = bp->session;
	spin_lock_irqsave(&session->trace_lock, flags);
	if (session->trace_count == RWMEM_TRACE_QUEUE_LEN) {
		session->trace_tail =
			(session->trace_tail + 1) % RWMEM_TRACE_QUEUE_LEN;
		session->trace_count--;
		session->trace_lost++;
	}

	record = &session->traces[session->trace_head];
	record->seq = ++session->next_trace_seq;
	record->timestamp_ns = ktime_get_mono_fast_ns();
	record->pid = task_tgid_nr(current);
	record->tid = task_pid_nr(current);
	record->pc = instruction_pointer(regs);
	for (i = 0; i < ARRAY_SIZE(record->regs); i++)
		record->regs[i] = regs->regs[i];
	record->sp = regs->sp;
	record->pstate = regs->pstate;

	session->trace_head =
		(session->trace_head + 1) % RWMEM_TRACE_QUEUE_LEN;
	session->trace_count++;
	spin_unlock_irqrestore(&session->trace_lock, flags);

	if (!rwmem_trace_step_begin(bp) && bp->event)
		perf_event_disable(bp->event);
}

static void rwmem_trace_handler(struct perf_event *event,
				struct perf_sample_data *data,
				struct pt_regs *regs)
{
	struct rwmem_trace_node *bp = event->overflow_handler_context;

	(void)data;
	rwmem_trace_queue_hit(bp, regs);
}

static void rwmem_trace_destroy_nodes(struct list_head *nodes)
{
	struct rwmem_trace_node *bp;
	struct rwmem_trace_node *tmp;
	struct perf_event *event;

	list_for_each_entry_safe(bp, tmp, nodes, node) {
		list_del_init(&bp->node);
		WRITE_ONCE(bp->deleted, true);
		rwmem_trace_cancel_step(bp);
		if (bp->event) {
			event = bp->event;
			bp->event = NULL;
			rwmem_unregister_hw_breakpoint(event);
		}
		rwmem_trace_bp_put(bp);
	}
}

static int rwmem_trace_register_node(struct rwmem_session *session,
				     struct task_struct *task,
				     rwmem_u64 id,
				     rwmem_u64 addr,
				     struct rwmem_trace_node **out_bp)
{
	struct rwmem_trace_node *bp;
	struct perf_event_attr attr;
	struct perf_event *event;

	if (!task || !out_bp)
		return -EINVAL;
	*out_bp = NULL;

	bp = kzalloc(sizeof(*bp), GFP_KERNEL);
	if (!bp) {
		put_task_struct(task);
		return -ENOMEM;
	}

	bp->session = session;
	bp->task = task;
	bp->id = id;
	bp->addr = addr;
	bp->pid = task_tgid_nr(task);
	bp->tid = task_pid_nr(task);
	refcount_set(&bp->refs, 1);
	atomic_set(&bp->step_active, 0);
	INIT_LIST_HEAD(&bp->node);
	INIT_LIST_HEAD(&bp->step_node);

	hw_breakpoint_init(&attr);
	attr.bp_addr = addr;
	attr.bp_len = HW_BREAKPOINT_LEN_4;
	attr.bp_type = HW_BREAKPOINT_X;
	attr.exclude_kernel = 1;
	attr.exclude_hv = 1;

	event = rwmem_register_hw_breakpoint(&attr, rwmem_trace_handler, bp,
					     task);
	if (IS_ERR(event)) {
		int ret = PTR_ERR(event);

		put_task_struct(task);
		kfree(bp);
		return ret;
	}

	bp->event = event;
	*out_bp = bp;
	return 0;
}

static bool rwmem_trace_request_valid(const struct rwmem_tracepoint *req)
{
	return req->abi_version == RWMEM_TRACE_ABI_VERSION &&
	       req->struct_size == sizeof(*req);
}

static long rwmem_ioctl_trace_add(struct rwmem_session *session,
				  unsigned long arg)
{
	struct rwmem_tracepoint req;
	struct rwmem_trace_node *bp;
	struct task_struct **tasks = NULL;
	LIST_HEAD(new_nodes);
	rwmem_u32 task_count = 0;
	rwmem_u32 registered = 0;
	rwmem_u32 i;
	rwmem_u64 id;
	long first_error = 0;
	long ret;

	if (x_copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (!rwmem_trace_request_valid(&req) || req.pid <= 0 || !req.addr ||
	    (req.addr & (HW_BREAKPOINT_LEN_4 - 1)))
		return -EINVAL;

	ret = rwmem_trace_prepare_buffers(session);
	if (ret)
		return ret;

	mutex_lock(&session->lock);
	id = session->next_bp_id++;
	mutex_unlock(&session->lock);

	ret = rwmem_collect_process_threads(req.pid, &tasks, &task_count);
	if (ret)
		return ret;
	for (i = 0; i < task_count; i++) {
		struct task_struct *task = tasks[i];

		tasks[i] = NULL;
		ret = rwmem_trace_register_node(session, task, id, req.addr, &bp);
		if (ret) {
			if (!first_error)
				first_error = ret;
			continue;
		}
		list_add_tail(&bp->node, &new_nodes);
		registered++;
	}
	kfree(tasks);
	if (!registered) {
		rwmem_trace_destroy_nodes(&new_nodes);
		return first_error ? first_error : -ESRCH;
	}

	mutex_lock(&session->lock);
	list_splice_tail_init(&new_nodes, &session->breakpoints);
	mutex_unlock(&session->lock);

	req.id = id;
	req.registered_threads = registered;
	if (x_copy_to_user((void __user *)arg, &req, sizeof(req))) {
		struct rwmem_trace_node *item;
		struct rwmem_trace_node *tmp;
		LIST_HEAD(remove_nodes);

		mutex_lock(&session->lock);
		list_for_each_entry_safe(item, tmp, &session->breakpoints, node) {
			if (item->id == id)
				list_move_tail(&item->node, &remove_nodes);
		}
		mutex_unlock(&session->lock);
		rwmem_trace_destroy_nodes(&remove_nodes);
		return -EFAULT;
	}
	return 0;
}

static long rwmem_ioctl_trace_remove(struct rwmem_session *session,
				     unsigned long arg)
{
	struct rwmem_tracepoint req;
	struct rwmem_trace_node *bp;
	struct rwmem_trace_node *tmp;
	LIST_HEAD(remove_nodes);

	if (x_copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (!rwmem_trace_request_valid(&req) || !req.id)
		return -EINVAL;

	mutex_lock(&session->lock);
	list_for_each_entry_safe(bp, tmp, &session->breakpoints, node) {
		if (bp->id == req.id)
			list_move_tail(&bp->node, &remove_nodes);
	}
	mutex_unlock(&session->lock);

	if (list_empty(&remove_nodes))
		return -ENOENT;
	rwmem_trace_destroy_nodes(&remove_nodes);
	return 0;
}

static long rwmem_ioctl_trace_read_batch(struct rwmem_session *session,
					 unsigned long arg)
{
	struct rwmem_trace_read_batch req;
	unsigned long flags;
	rwmem_u32 first_count;
	rwmem_u32 count;
	long ret = 0;

	if (x_copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (req.abi_version != RWMEM_TRACE_ABI_VERSION ||
	    req.struct_size != sizeof(req) ||
	    req.capacity > RWMEM_TRACE_READ_BATCH_MAX ||
	    (req.capacity && !req.records_addr))
		return -EINVAL;

	ret = rwmem_trace_prepare_buffers(session);
	if (ret)
		return ret;

	mutex_lock(&session->trace_read_lock);
	spin_lock_irqsave(&session->trace_lock, flags);
	req.queued_before = session->trace_count;
	count = min(req.capacity, session->trace_count);
	first_count = min(count, RWMEM_TRACE_QUEUE_LEN - session->trace_tail);
	if (first_count)
		memcpy(session->read_buffer,
		       &session->traces[session->trace_tail],
		       (size_t)first_count * sizeof(*session->read_buffer));
	if (count > first_count)
		memcpy(session->read_buffer + first_count, session->traces,
		       (size_t)(count - first_count) *
			       sizeof(*session->read_buffer));

	session->trace_tail =
		(session->trace_tail + count) % RWMEM_TRACE_QUEUE_LEN;
	session->trace_count -= count;
	req.queued_after = session->trace_count;
	req.lost = session->trace_lost;
	session->trace_lost = 0;
	spin_unlock_irqrestore(&session->trace_lock, flags);

	req.count = count;
	req.record_size = sizeof(struct rwmem_trace_record);
	if (count &&
	    x_copy_to_user((void __user *)(unsigned long)req.records_addr,
			   session->read_buffer,
			   (size_t)count * sizeof(*session->read_buffer)))
		ret = -EFAULT;
	if (!ret && x_copy_to_user((void __user *)arg, &req, sizeof(req)))
		ret = -EFAULT;
	mutex_unlock(&session->trace_read_lock);
	return ret;
}

static void rwmem_trace_clear(struct rwmem_session *session)
{
	unsigned long flags;

	mutex_lock(&session->trace_read_lock);
	spin_lock_irqsave(&session->trace_lock, flags);
	session->trace_head = 0;
	session->trace_tail = 0;
	session->trace_count = 0;
	session->trace_lost = 0;
	spin_unlock_irqrestore(&session->trace_lock, flags);
	mutex_unlock(&session->trace_read_lock);
}

static bool create_device_node;
module_param(create_device_node, bool, 0644);
MODULE_PARM_DESC(create_device_node,
		 "create /dev/rwmem through class/device APIs during module init");

int rwmem_open(struct inode *inode, struct file *filp)
{
	struct rwmem_session *session;

	(void)inode;
	session = kzalloc(sizeof(*session), GFP_KERNEL);
	if (!session)
		return -ENOMEM;

	mutex_init(&session->lock);
	INIT_LIST_HEAD(&session->breakpoints);
	session->next_bp_id = 1;
	spin_lock_init(&session->trace_lock);
	mutex_init(&session->trace_read_lock);
	filp->private_data = session;
	return 0;
}

int rwmem_release(struct inode *inode, struct file *filp)
{
	struct rwmem_session *session = filp->private_data;
	LIST_HEAD(remove_nodes);

	(void)inode;
	if (!session)
		return 0;

	mutex_lock(&session->lock);
	list_splice_init(&session->breakpoints, &remove_nodes);
	mutex_unlock(&session->lock);
	rwmem_trace_destroy_nodes(&remove_nodes);
	vfree(session->read_buffer);
	vfree(session->traces);
	kfree(session);
	filp->private_data = NULL;
	return 0;
}

static ssize_t rwmem_copy_remote_to_user(struct pid *pid_struct,
					 size_t remote_addr,
					 char __user *local_buf,
					 size_t size)
{
	size_t copied = 0;

	while (copied < size) {
		size_t phy_addr;
		size_t chunk_size;
		size_t chunk_done;
		pte_t *pte = NULL;
		bool old_pte_can_read;

		phy_addr = get_proc_phy_addr(pid_struct, remote_addr + copied,
					     (pte_t *)&pte);
		if (!phy_addr) {
			break;
		}

		old_pte_can_read = is_pte_can_read(pte);
		if (!old_pte_can_read && !change_pte_read_status(pte, true)) {
			break;
		}

		chunk_size = size_inside_page(phy_addr, size - copied);
		chunk_done = read_ram_physical_addr(phy_addr, local_buf + copied,
						    false, chunk_size);

		if (!old_pte_can_read) {
			change_pte_read_status(pte, false);
		}

		copied += chunk_done;
		if (chunk_done != chunk_size) {
			break;
		}
	}

	return copied ? (ssize_t)copied : -EFAULT;
}

static ssize_t rwmem_copy_user_to_remote(struct pid *pid_struct,
					 size_t remote_addr,
					 const char __user *local_buf,
					 size_t size)
{
	size_t copied = 0;

	while (copied < size) {
		size_t phy_addr;
		size_t chunk_size;
		size_t chunk_done;
		pte_t *pte = NULL;
		bool old_pte_can_write;

		phy_addr = get_proc_phy_addr(pid_struct, remote_addr + copied,
					     (pte_t *)&pte);
		if (!phy_addr) {
			break;
		}

		old_pte_can_write = is_pte_can_write(pte);
		if (!old_pte_can_write &&
		    !change_pte_write_status(pte, true)) {
			break;
		}

		chunk_size = size_inside_page(phy_addr, size - copied);
		chunk_done = write_ram_physical_addr(
			phy_addr, (char __user *)local_buf + copied, false,
			chunk_size);

		if (!old_pte_can_write) {
			change_pte_write_status(pte, false);
		}

		copied += chunk_done;
		if (chunk_done != chunk_size) {
			break;
		}
	}

	return copied ? (ssize_t)copied : -EFAULT;
}

static long rwmem_ioctl_copy(unsigned long arg, bool write_remote)
{
	struct rwmem_io req;
	struct pid *pid_struct;
	ssize_t ret;

	if (x_copy_from_user(&req, (void __user *)arg, sizeof(req))) {
		return -EFAULT;
	}

	if (req.flags != 0 || req.pid <= 0 || req.remote_addr == 0 ||
	    req.local_addr == 0 || req.size == 0) {
		return -EINVAL;
	}

	if (req.size > SSIZE_MAX) {
		return -EINVAL;
	}

	pid_struct = find_get_pid((pid_t)req.pid);
	if (!pid_struct) {
		return -EINVAL;
	}

	if (write_remote) {
		ret = rwmem_copy_user_to_remote(
			pid_struct, (size_t)req.remote_addr,
			(const char __user *)(unsigned long)req.local_addr,
			(size_t)req.size);
	} else {
		ret = rwmem_copy_remote_to_user(
			pid_struct, (size_t)req.remote_addr,
			(char __user *)(unsigned long)req.local_addr,
			(size_t)req.size);
	}

	put_pid(pid_struct);
	return ret;
}

long rwmem_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct rwmem_session *session = filp->private_data;

	switch (cmd) {
	case RWMEM_IOCTL_READ_MEM:
		return rwmem_ioctl_copy(arg, false);
	case RWMEM_IOCTL_WRITE_MEM:
		return rwmem_ioctl_copy(arg, true);
	case RWMEM_IOCTL_TRACE_ADD:
		return session ? rwmem_ioctl_trace_add(session, arg) : -EINVAL;
	case RWMEM_IOCTL_TRACE_REMOVE:
		return session ? rwmem_ioctl_trace_remove(session, arg) : -EINVAL;
	case RWMEM_IOCTL_TRACE_READ_BATCH:
		return session ? rwmem_ioctl_trace_read_batch(session, arg) :
				 -EINVAL;
	case RWMEM_IOCTL_TRACE_CLEAR:
		if (!session)
			return -EINVAL;
		rwmem_trace_clear(session);
		return 0;
	default:
		return -EINVAL;
	}
}

static int __init rwmem_dev_init(void)
{
	int result;
	struct device *device;

	pr_info("rwMem: init start, create_device_node=%d\n",
		create_device_node);
	rwmem_user_enable_single_step_fn =
		(rwmem_user_step_fn)rwmem_lookup_symbol(
			"user_enable_single_step");
	rwmem_user_disable_single_step_fn =
		(rwmem_user_step_fn)rwmem_lookup_symbol(
			"user_disable_single_step");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 0, 0)
	rwmem_register_step_hook_fn =
		(rwmem_step_hook_fn)rwmem_lookup_symbol(
			"register_user_step_hook");
	rwmem_unregister_step_hook_fn =
		(rwmem_step_hook_fn)rwmem_lookup_symbol(
			"unregister_user_step_hook");
#else
	rwmem_register_step_hook_fn =
		(rwmem_step_hook_fn)rwmem_lookup_symbol("register_step_hook");
	rwmem_unregister_step_hook_fn =
		(rwmem_step_hook_fn)rwmem_lookup_symbol("unregister_step_hook");
#endif
	rwmem_register_hw_breakpoint =
		(rwmem_register_hw_breakpoint_fn_t)rwmem_lookup_symbol(
			"register_user_hw_breakpoint");
	rwmem_unregister_hw_breakpoint =
		(rwmem_unregister_hw_breakpoint_fn_t)rwmem_lookup_symbol(
			"unregister_hw_breakpoint");
	if (!rwmem_user_enable_single_step_fn ||
	    !rwmem_user_disable_single_step_fn ||
	    !rwmem_register_step_hook_fn ||
	    !rwmem_unregister_step_hook_fn ||
	    !rwmem_register_hw_breakpoint ||
	    !rwmem_unregister_hw_breakpoint) {
		pr_err("rwMem: tracepoint kernel helpers unavailable\n");
		return -ENOENT;
	}
	rwmem_register_step_hook_fn(&rwmem_trace_step_hook);
	memset(&g_rwProcMem_dev, 0, sizeof(g_rwProcMem_dev));

	result = alloc_chrdev_region(&g_rwProcMem_devno, 0, 1, DEV_FILENAME);
	if (result < 0) {
		pr_err("rwMem: alloc_chrdev_region failed %d\n", result);
		goto fail;
	}
	g_rwProcMem_major = MAJOR(g_rwProcMem_devno);

	cdev_init(&g_rwProcMem_dev.cdev, &rwmem_fops);
	g_rwProcMem_dev.cdev.owner = THIS_MODULE;
	result = cdev_add(&g_rwProcMem_dev.cdev, g_rwProcMem_devno, 1);
	if (result) {
		pr_err("rwMem: cdev_add failed %d\n", result);
		goto fail_unregister;
	}
	g_rwProcMem_dev.cdev_added = true;

	if (!create_device_node) {
		pr_info("rwMem: loaded major=%d minor=%d; create node with: mknod /dev/%s c %d 0\n",
			g_rwProcMem_major, MINOR(g_rwProcMem_devno),
			DEV_FILENAME, g_rwProcMem_major);
		return 0;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	g_Class_devp = class_create(DEV_FILENAME);
#else
	g_Class_devp = class_create(THIS_MODULE, DEV_FILENAME);
#endif
	if (IS_ERR(g_Class_devp)) {
		result = PTR_ERR(g_Class_devp);
		g_Class_devp = NULL;
		pr_err("rwMem: class_create failed %d\n", result);
		goto fail_del_cdev;
	}
	g_rwProcMem_dev.class_created = true;

	device = device_create(g_Class_devp, NULL, g_rwProcMem_devno, NULL,
			       "%s", DEV_FILENAME);
	if (IS_ERR(device)) {
		result = PTR_ERR(device);
		pr_err("rwMem: device_create failed %d\n", result);
		goto fail_destroy_class;
	}
	g_rwProcMem_dev.device_created = true;
	pr_info("rwMem: loaded major=%d minor=%d\n", g_rwProcMem_major,
		MINOR(g_rwProcMem_devno));
	return 0;

fail_destroy_class:
	if (g_rwProcMem_dev.class_created) {
		class_destroy(g_Class_devp);
		g_rwProcMem_dev.class_created = false;
		g_Class_devp = NULL;
	}
fail_del_cdev:
	if (g_rwProcMem_dev.cdev_added) {
		cdev_del(&g_rwProcMem_dev.cdev);
		g_rwProcMem_dev.cdev_added = false;
	}
fail_unregister:
	unregister_chrdev_region(g_rwProcMem_devno, 1);
fail:
	rwmem_unregister_step_hook_fn(&rwmem_trace_step_hook);
	pr_err("rwMem: init failed %d\n", result);
	return result;
}

static void __exit rwmem_dev_exit(void)
{
	if (g_rwProcMem_dev.device_created) {
		device_destroy(g_Class_devp, g_rwProcMem_devno);
		g_rwProcMem_dev.device_created = false;
	}
	if (g_rwProcMem_dev.class_created) {
		class_destroy(g_Class_devp);
		g_rwProcMem_dev.class_created = false;
		g_Class_devp = NULL;
	}
	if (g_rwProcMem_dev.cdev_added) {
		cdev_del(&g_rwProcMem_dev.cdev);
		g_rwProcMem_dev.cdev_added = false;
	}
	unregister_chrdev_region(g_rwProcMem_devno, 1);
	rwmem_unregister_step_hook_fn(&rwmem_trace_step_hook);
	pr_info("rwMem: unloaded\n");
}

module_init(rwmem_dev_init);
module_exit(rwmem_dev_exit);

MODULE_AUTHOR("rwMem");
MODULE_DESCRIPTION("high-performance memory IO and execute tracepoint bridge");
MODULE_VERSION("1.0-rwmem-trace");
MODULE_LICENSE("GPL");
