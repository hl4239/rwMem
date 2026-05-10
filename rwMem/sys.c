#include "sys.h"
#include "api_proxy.h"
#include "linux/limits.h"
#include "linux/pid.h"
#include "linux/printk.h"
#include "linux/slab.h"
#include "linux/string.h"
#include "linux/version.h"
#include "linux/err.h"
#include "phy_mem.h"

#ifndef SSIZE_MAX
#define SSIZE_MAX ((ssize_t)(SIZE_MAX >> 1))
#endif

int rwmem_open(struct inode *inode, struct file *filp)
{
	return 0;
}

int rwmem_release(struct inode *inode, struct file *filp)
{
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
	switch (cmd) {
	case RWMEM_IOCTL_READ_MEM:
		return rwmem_ioctl_copy(arg, false);
	case RWMEM_IOCTL_WRITE_MEM:
		return rwmem_ioctl_copy(arg, true);
	default:
		return -EINVAL;
	}
}

static int __init rwmem_dev_init(void)
{
	int result;

	printk(KERN_INFO "load %s\n", DEV_FILENAME);

	g_rwProcMem_devp = kmalloc(sizeof(struct rwmem_dev), GFP_KERNEL);
	if (!g_rwProcMem_devp) {
		result = -ENOMEM;
		goto fail;
	}
	memset(g_rwProcMem_devp, 0, sizeof(struct rwmem_dev));

	result = alloc_chrdev_region(&g_rwProcMem_devno, 0, 1, DEV_FILENAME);
	g_rwProcMem_major = MAJOR(g_rwProcMem_devno);
	if (result < 0) {
		printk(KERN_EMERG "rwmem alloc_chrdev_region failed %d\n",
		       result);
		goto fail_free_dev;
	}

	g_rwProcMem_devp->pcdev = kmalloc(sizeof(struct cdev), GFP_KERNEL);
	if (!g_rwProcMem_devp->pcdev) {
		result = -ENOMEM;
		goto fail_unregister;
	}

	cdev_init(g_rwProcMem_devp->pcdev,
		  (struct file_operations *)&rwmem_fops);
	g_rwProcMem_devp->pcdev->owner = THIS_MODULE;
	g_rwProcMem_devp->pcdev->ops = (struct file_operations *)&rwmem_fops;

	result = cdev_add(g_rwProcMem_devp->pcdev, g_rwProcMem_devno, 1);
	if (result) {
		printk(KERN_NOTICE "Error in cdev_add()\n");
		goto fail_free_cdev;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	g_Class_devp = class_create(DEV_FILENAME);
#else
	g_Class_devp = class_create(THIS_MODULE, DEV_FILENAME);
#endif
	if (IS_ERR(g_Class_devp)) {
		result = PTR_ERR(g_Class_devp);
		goto fail_del_cdev;
	}

	device_create(g_Class_devp, NULL, g_rwProcMem_devno, NULL, "%s",
		      DEV_FILENAME);
	return 0;

fail_del_cdev:
	cdev_del(g_rwProcMem_devp->pcdev);
fail_free_cdev:
	kfree(g_rwProcMem_devp->pcdev);
fail_unregister:
	unregister_chrdev_region(g_rwProcMem_devno, 1);
fail_free_dev:
	kfree(g_rwProcMem_devp);
fail:
	return result;
}

static void __exit rwmem_dev_exit(void)
{
	device_destroy(g_Class_devp, g_rwProcMem_devno);
	class_destroy(g_Class_devp);

	cdev_del(g_rwProcMem_devp->pcdev);
	unregister_chrdev_region(g_rwProcMem_devno, 1);
	kfree(g_rwProcMem_devp->pcdev);
	kfree(g_rwProcMem_devp);
	printk(KERN_INFO "unload %s\n", DEV_FILENAME);
}

module_init(rwmem_dev_init);
module_exit(rwmem_dev_exit);

MODULE_AUTHOR("rwMem");
MODULE_DESCRIPTION("process_vm_readv/writev transparent kernel memory bridge");
MODULE_LICENSE("GPL");
