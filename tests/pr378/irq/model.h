/* SPDX-License-Identifier: GPL-2.0-only */
/* Userspace model. Two barriers order the worker and remove in one specific
 * schedule. The other cases run on one thread. No device access. */
#include <pthread.h>
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint64_t resource_size_t;
typedef int irqreturn_t;

enum { IRQ_NONE, IRQ_HANDLED, ISP_IRQ_STATUS=0x41000, ISP_IRQ_ENABLE=0x41004,
       ISP_IRQ_CLEAR=0x41024, ISP_REG_41020=0x41020, FW_CHAN_TYPE_OUT=0, FW_CHAN_TYPE_IN=1,
       FTHD_RINGBUF_ENTRY_SIZE=64, FTHD_RINGBUF_ADDRESS_FLAGS=0, FTHD_RINGBUF_REQUEST_SIZE=4,
       FTHD_RINGBUF_RESPONSE_SIZE=8, FTHD_MEM_SHAREDMALLOC=6 };
struct work_struct { int placeholder; };
struct resource { const char *name; resource_size_t start, end; };
struct isp_mem_obj { struct resource base; unsigned int type; resource_size_t size, size_aligned, offset; };
struct fw_channel {
    u32 offset, size, source, type;
    struct { int idx; } ringbuf;
    int lock, wq;
    const char *name;
};
struct pci_dev { int irq; };
struct fthd_private {
    struct pci_dev *pdev;
    struct work_struct irq_work;
    int io_lock, num_channels;
    struct resource *mem;
    void *s2_io, *isp_io, *s2_mem;
    struct fw_channel **channels, *channel_io, *channel_debug, *channel_terminal,
        *channel_io_t2h, *channel_buf_h2t, *channel_buf_t2h, *channel_shared_malloc;
};
static struct fthd_private cam;
static struct fw_channel ring, *slot;
static struct resource root;
static struct pci_dev pci;
static struct isp_mem_obj mock_obj;
static jmp_buf escape;
static struct {
    int pending, reads, clears, wakes, scheduled, freed, disables, cancelled;
    int stop, rearm_after_free, disable_after_free, uninit, unmap, rearm;
    int attempts, alloc_fails, resource_fails, allocated, reserved;
    int doorbells, lock_count, refill, size_reads, failures;
    int pause_after_reads, worker_running;
    u32 at_free_isp, at_free_cfg;
    u32 enabled, cfg94, ram[128];
} s;
enum { ALLOC_LIMIT=1, REFILL_LIMIT, EMPTY_LIMIT };

static u32 status(int reg)
{
    assert(reg == ISP_IRQ_STATUS && !s.unmap && cam.io_lock && ++s.reads <= 1024);
    return s.pending ? 0x10 : 0;
}

static void wr(u32 val, int reg)
{
    assert(!s.unmap);
    if (reg == ISP_IRQ_ENABLE) s.enabled = val;
    if (reg == ISP_IRQ_CLEAR) {
        assert(cam.io_lock);
        s.clears++;
        if (s.pending > 0) s.pending--;
    }
    if (reg == ISP_REG_41020 && val) {
        assert(cam.io_lock);
        s.doorbells++;
        if (s.refill) {
            if (s.doorbells == 1024) longjmp(escape, REFILL_LIMIT);
            s.ram[16 * ((s.doorbells - 1) % ring.size)] = 0;
        }
    }
}

static void pci_write_config_dword(struct pci_dev *p, int reg, u32 val)
{
    assert(p == &pci && !s.unmap);
    if (reg == 0x94) {
        s.cfg94 = val;
        if (val) s.rearm++;
        if (s.freed && val) s.rearm_after_free++;
    }
}

static void *alloc(void)
{
    if (s.attempts == 1024) longjmp(escape, ALLOC_LIMIT);
    s.attempts++;
    if (s.alloc_fails) { s.alloc_fails--; return NULL; }
    assert(!s.allocated++);
    return &mock_obj;
}
static int reserve(struct resource *r, resource_size_t len)
{
    if (s.resource_fails) { s.resource_fails--; return -EBUSY; }
    assert(!s.reserved++);
    r->start = 256;
    r->end = r->start + len - 1;
    return 0;
}
#define kzalloc(n,f) alloc()
#define kfree(p) do { if ((void *)(p)==(void *)&mock_obj) assert(s.allocated--==1); } while (0)
#define allocate_resource(root,r,len,...) reserve(r,len)
#define release_resource(p) assert(s.reserved--==1)

static u32 read_word(u32 off)
{
    assert(!s.unmap && off < sizeof(s.ram));
    if (off == FTHD_RINGBUF_REQUEST_SIZE) {
        if (!s.ram[off/4] && s.size_reads == 1024) longjmp(escape, EMPTY_LIMIT);
        s.size_reads++;
    }
    return s.ram[off/4];
}
#define FTHD_S2_MEM_READ(off) read_word(off)
#define FTHD_S2_MEM_WRITE(x,off) (s.ram[(off)/4] = (x))
#define FTHD_S2_MEMCPY_FROMIO(p,off,n) memcpy(p,&s.ram[(off)/4],n)
#define FTHD_S2_MEMCPY_TOIO(off,p,n) memcpy(&s.ram[(off)/4],p,n)
#define FTHD_ISP_REG_READ(r) status(r)
#define FTHD_ISP_REG_WRITE(v,r) wr(v,r)
#define container_of(ptr,t,m) ((t *)((char *)(ptr)-offsetof(t,m)))
#define wmb() ((void)0)
static pthread_t thread;
static pthread_barrier_t gate;
static void meet(void)
{
    int rc = pthread_barrier_wait(&gate);
    assert(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void unlock(int *lock)
{
    assert(*lock);
    *lock = 0;
    s.lock_count--;
    if (s.pause_after_reads && s.reads == s.pause_after_reads) {
        assert(!s.lock_count && lock == &cam.io_lock);
        s.pause_after_reads = 0;
        meet(); /* Let remove run after we read status and drop io_lock. */
        meet(); /* Continue when cancel_work_sync waits for us. */
    }
}
#define spin_lock_irq(p) do { assert(!*(p)); *(p)=1; s.lock_count++; } while(0)
#define spin_unlock_irq(p) unlock(p)
#define spin_lock_irqsave(p,flags) do { flags=1; spin_lock_irq(p); } while(0)
#define spin_unlock_irqrestore(p,flags) do { assert(flags); spin_unlock_irq(p); } while(0)
#define BUG_ON(x) assert(!(x))
#define pr_debug(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define pr_info(...) ((void)0)
#define pr_err(...) ((void)0)
#define dev_err_ratelimited(...) (s.failures++)
#define dev_err(...) ((void)0)
#define dev_info(...) ((void)0)
#define wake_up_interruptible(q) (s.wakes++)
#define schedule_work(w) (s.scheduled++)
#define fthd_buffer_return_handler(...) assert(0)
static void disable_irq(int irq)
{
    assert(!s.lock_count && irq == pci.irq);
    s.disables++;
    if (s.freed) s.disable_after_free++;
}
static void free_irq(int irq, struct fthd_private *priv)
{
    assert(!s.lock_count && !s.freed && irq == pci.irq && priv == &cam);
    s.at_free_isp = s.enabled;
    s.at_free_cfg = s.cfg94;
    s.freed++;
}
static void cancel_work_sync(struct work_struct *w)
{
    assert(w == &cam.irq_work && !s.lock_count && s.freed == 1);
    assert(!s.cancelled && !s.unmap && !s.uninit);
    if (s.worker_running) {
        meet();
        assert(!pthread_join(thread, NULL));
        s.worker_running = 0;
    }
    s.cancelled++;
}
#define pci_get_drvdata(p) (&cam)
#define pci_set_drvdata(p,d) ((void)0)
#define fthd_debugfs_exit(p) ((void)0)
#define fthd_v4l2_unregister(p) ((void)0)
#define fthd_isp_cmd_stop(p) (s.stop++)
#define isp_powerdown(p) ((void)0)
#define isp_uninit(p) do { assert(s.cancelled==1 && s.stop<=1); s.uninit++; } while (0)
#define fthd_buffer_exit(p) ((void)0)
#define pci_disable_msi(p) ((void)0)
#define fthd_pci_release_mem(p) (s.unmap++)
#define pci_disable_device(p) assert(s.unmap && !s.enabled && !s.cfg94 && s.uninit==1)
