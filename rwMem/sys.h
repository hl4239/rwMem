#ifndef _KERNEL_RWMEM_SYS_H_
#define _KERNEL_RWMEM_SYS_H_
#include <linux/sched.h>
#include <asm/io.h>
#include <asm/uaccess.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/cdev.h>
#include <linux/device.h>

#include "include/rwmem_uapi.h"

static int g_rwProcMem_major;
static dev_t g_rwProcMem_devno;

struct rwmem_dev {
	struct cdev cdev;
	bool cdev_added;
	bool class_created;
	bool device_created;
};

static struct rwmem_dev g_rwProcMem_dev;
static struct class *g_Class_devp;

int rwmem_open(struct inode *inode, struct file *filp);
int rwmem_release(struct inode *inode, struct file *filp);
long rwmem_ioctl(struct file *filp, unsigned int cmd, unsigned long arg);

static const struct file_operations rwmem_fops = {
	.owner = THIS_MODULE,

	.llseek = no_llseek,
	.unlocked_ioctl = rwmem_ioctl,
	.open = rwmem_open,
	.release = rwmem_release,
};

#endif
