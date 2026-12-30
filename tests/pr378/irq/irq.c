// SPDX-License-Identifier: GPL-2.0-only
/* Compare PR #378 immediately before and after eef18d7. */
#include "model.h"
#include "driver.inc"

static void init(int pending, struct fw_channel **target)
{
    memset(&s, 0, sizeof(s));
    ring = (struct fw_channel){ .size = 2, .type = FW_CHAN_TYPE_IN, .name = "test" };
    slot = &ring;
    cam = (struct fthd_private){ .pdev = &pci, .num_channels = 1, .channels = &slot,
        .mem = &root, .s2_io = &s, .isp_io = &s, .s2_mem = &s };
    *target = &ring;
    assert(!fthd_irq_enable(&cam) && s.cfg94 == 0x200 && s.enabled == 0xf8);
    s.rearm = 0;
    s.pending = pending;
    s.ram[1] = 32;
    s.ram[16] = 1; /* slot 1 is not ready */
}

static int worker(void)
{
    switch (setjmp(escape)) {
    case 0:
        fthd_irq_work(&cam.irq_work);
        assert(!s.lock_count && !ring.lock && !cam.io_lock);
        return 0;
    /* Stop a long-running control without waiting for a wall-clock timeout. */
    case ALLOC_LIMIT: return ALLOC_LIMIT;
    case REFILL_LIMIT: return REFILL_LIMIT;
    case EMPTY_LIMIT: return EMPTY_LIMIT;
    default: assert(0);
    }
}

static void boundary(int pending)
{
    init(pending, &cam.channel_io);
    const int limit = pending < 0 || pending >= 500;
    int clears = limit ? 500 : pending;
    assert(worker() == 0 && !s.freed);
    assert(s.clears == clears && s.wakes == clears);
    assert(s.reads == clears + !limit && s.disables == limit);
    assert(s.rearm == !(limit && STAGE) && s.cfg94 == (s.rearm ? 0x200 : 0));
    printf("pending=%d clears=%d reads=%d left=%d disable_irq=%d final_0x200_write=%d\n",
           pending, s.clears, s.reads, s.pending, s.disables, s.rearm);
}

static void complete_request(void)
{
    assert(s.doorbells == 1 && s.allocated && s.reserved);
    assert(ring.ringbuf.idx == 1 && s.ram[0] == 321 && mock_obj.size == 96);
    s.ram[16] = 320; /* Ask for the allocation back through the next slot. */
    s.pending = 1;
    assert(!worker() && s.doorbells == 2 && !s.allocated && !s.reserved);
    assert(!ring.ringbuf.idx && s.ram[16] == 1);
}

static void request(int fail_reservation, int transient)
{
    init(1, &cam.channel_shared_malloc);
    const char *kind = fail_reservation ? "allocate_resource" : "kzalloc";
    int count = transient ? 1 : 1025;
    if (fail_reservation) s.resource_fails = count;
    else s.alloc_fails = count;
    int result = worker();
    assert(s.clears == 1 && !s.pending && !s.disables);
    printf("%s %s first dispatch attempts=%d status_reads=%d replies=%d idx=%d %s\n",
           kind, transient ? "once" : "persistent", s.attempts, s.reads,
           s.doorbells, ring.ringbuf.idx, result ? "harness cutoff" : "returned");
    if (!STAGE) {
        if (transient) {
            assert(!result && s.attempts == 2 && s.reads == 2);
            complete_request();
        } else {
            assert(result == ALLOC_LIMIT && s.attempts == 1024 && s.reads == 1);
            assert(!s.doorbells && !s.allocated && !s.reserved && !ring.ringbuf.idx);
        }
        return;
    }
    assert(!result && s.attempts == 1 && s.reads == 2 && s.failures == 1);
    assert(!s.doorbells && !s.allocated && !s.reserved && !ring.ringbuf.idx);
    assert(s.ram[0] == 0 && s.ram[1] == 32 && s.rearm == 1);
    /* A spurious interrupt is ignored. Supply a new matching interrupt explicitly. */
    assert(fthd_irq_handler(0, &cam) == IRQ_NONE && !s.scheduled);
    s.pending = 1;
    assert(fthd_irq_handler(0, &cam) == IRQ_HANDLED && s.scheduled == 1);
    assert(!worker() && s.attempts == 2 && s.clears == 2 && s.rearm == 2);
    printf("  after next matching IRQ attempts=%d replies=%d idx=%d\n",
           s.attempts, s.doorbells, ring.ringbuf.idx);
    if (transient) {
        assert(s.failures == 1);
        complete_request();
    } else {
        assert(s.failures == 2 && !s.doorbells && !ring.ringbuf.idx);
        assert(!s.allocated && !s.reserved);
        fthd_pci_remove(&pci);
        assert(s.cancelled == 1 && s.unmap == 1);
    }
}

static void empty_request(void)
{
    init(1, &cam.channel_shared_malloc);
    s.ram[1] = 0;
    assert(worker() == (STAGE ? 0 : EMPTY_LIMIT));
    assert(!s.attempts && !s.doorbells && !ring.ringbuf.idx);
    assert(s.size_reads == (STAGE ? 1 : 1024) && s.failures == STAGE);
    printf("zero size: size_reads=%d attempts=%d replies=%d idx=%d %s\n",
           s.size_reads, s.attempts, s.doorbells, ring.ringbuf.idx,
           STAGE ? "returned" : "harness cutoff");
}

/* The retry is keyed to the status bit, even within one worker dispatch. */
static void reasserted(void)
{
    init(2, &cam.channel_shared_malloc);
    s.resource_fails = 1;
    assert(!worker() && s.clears == 2 && s.attempts == 2);
    assert(s.failures == STAGE && s.doorbells == 1 && s.rearm == 1);
    if (STAGE) puts("two matching pending passes in one worker: one failure then one successful reply");
    complete_request();
    if (!STAGE) return;
    init(-1, &cam.channel_shared_malloc);
    s.resource_fails = 1025;
    assert(!worker() && s.clears == 500 && s.attempts == 500 && s.failures == 500);
    assert(!s.doorbells && !s.allocated && !s.reserved && !ring.ringbuf.idx);
    assert(s.disables == 1 && !s.rearm);
    puts("permanently asserted bit + persistent failure: 500 attempts in 500 passes, disable_irq once");
}

static void refill(void)
{
    init(1, &cam.channel_io_t2h);
    s.refill = 1;
    ring.size = 1;
    assert(worker() == REFILL_LIMIT && s.reads == 1 && s.doorbells == 1024);
    puts("synthetic continuous refill: 1024 replies, 1 status read (harness cutoff)");
}

/* Stop the already-running worker after its final status read, outside
 * io_lock. The teardown thread then reaches cancel_work_sync and waits. */
static void *dispatch(void *unused)
{
    fthd_irq_work(&cam.irq_work);
    return NULL;
}
static void teardown(int stuck)
{
    init(stuck ? -1 : 1, &cam.channel_io);
    assert(fthd_irq_handler(0, &cam) == IRQ_HANDLED && s.scheduled == 1);
    s.pause_after_reads = s.reads + (stuck ? 500 : 2);
    s.worker_running = 1;
    assert(!pthread_barrier_init(&gate, NULL, 2));
    assert(!pthread_create(&thread, NULL, dispatch, NULL));
    meet();
    assert(s.clears == (stuck ? 499 : 1) && !s.freed && !s.lock_count);
    fthd_pci_remove(&pci);
    assert(!pthread_barrier_destroy(&gate));
    assert(s.freed == 1 && s.cancelled == 1 && s.unmap == 1 && !s.worker_running);
    assert(s.at_free_isp == (STAGE ? 0 : 0xf8) && s.at_free_cfg == 0);
    assert(s.rearm_after_free == !(stuck && STAGE));
    assert(s.disable_after_free == stuck && !s.enabled && !s.cfg94);
    printf("remove during %s worker: at free_irq ISP=%#x cfg94=%#x, "
           "after free_irq writes_of_0x200_to_0x94=%d disable_irq=%d, final ISP=%#x cfg94=%#x\n",
           stuck ? "stuck" : "quiet", s.at_free_isp, s.at_free_cfg,
           s.rearm_after_free, s.disable_after_free, s.enabled, s.cfg94);
}

int main(void)
{
    init(0, &cam.channel_io);
    assert(fthd_irq_handler(0, &cam) == IRQ_NONE && !s.scheduled);
    s.pending = 1;
    assert(fthd_irq_handler(0, &cam) == IRQ_HANDLED && s.scheduled == 1);
    assert(!worker() && s.wakes == 1 && s.clears == 1 && s.rearm == 1);
    init(1, &cam.channel_shared_malloc);
    assert(!worker() && s.attempts == 1);
    complete_request();
    puts("normal IRQ and allocation/free controls passed");
    request(0, 0);
    request(1, 0);
    request(0, 1);
    request(1, 1);
    empty_request();
    reasserted();
    boundary(499);
    boundary(500);
    boundary(501);
    boundary(-1);
    teardown(0);
    teardown(1);
    refill();
    return 0;
}
