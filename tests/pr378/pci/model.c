// SPDX-License-Identifier: GPL-2.0-only
// Single-threaded ownership and call order model.
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
typedef unsigned int u32;
typedef int pm_message_t;
struct pci_device_id { int unused; };
struct pci_dev { struct fthd_private *data; int irq; };
struct resource { int start, end; };
struct fthd_private {
    struct pci_dev *pdev;
    struct resource *iommu;
    void *s2_io, *s2_mem, *isp_io, *mem, *firmware;
    int s2_io_len, s2_mem_len, isp_io_len, users, ddr_model, ddr_speed;
    int frame_rate, dma_mask, irq_work, io_lock;
};
enum failure {
    OK, PRIVATE, ENABLE, S2_IO, S2_MEM, ISP_IO, MSI, IRQ, DMA, IOMMU,
    LINK, DDR, ISP, START, PRINT, CONFIG, INFO, LOAD, VIDEO, DEBUG,
    DMA64, RESOLUTION, POWERDOWN
};
static enum failure fault;
static int maps;
static struct {
    struct fthd_private priv;
    struct resource iommu;
    int reg[3], req, mapped;
    int obj, buf, enabled, msi, irq, isp, video, debug;
    unsigned int mask, cfg, at_free_mask, at_free_cfg;
    int drained, freed, reads;
    int mask_writes, cfg_writes, initialised, stops, powerdowns;
    char log[1024];
} s;
static void event(const char *e)
{
    assert(strlen(s.log)+strlen(e)+1<sizeof(s.log));
    strcat(s.log,e);
    strcat(s.log," ");
}
static int get(int *v,enum failure f)
{
    assert(!*v);
    if(f==fault) return -EIO;
    *v=1;
    return 0;
}
static void drop(int *v) { assert(*v); *v=0; }
static void *alloc(size_t size)
{
    if(size==sizeof(s.priv)) {
        if(get(&s.obj,PRIVATE)) return NULL;
        memset(&s.priv,0,size);
        return &s.priv;
    }
    assert(size==sizeof(s.iommu));
    return get(&s.buf,IOMMU) ? NULL : &s.iommu;
}
static void kfree(void *p)
{
    if(!p) return;
    if(p==&s.priv) { assert(!s.irq && s.freed==s.drained && !s.mapped); drop(&s.obj); }
    else { assert(p==&s.iommu && !s.irq && s.drained==s.freed && s.drained); event("buffer-release"); drop(&s.buf); }
}
#define FTHD_PCI_S2_IO 0
#define FTHD_PCI_S2_MEM 2
#define FTHD_PCI_ISP_IO 4
#define FTHD_FRAME_RATE_MAX 30
#define KERNEL_VERSION(a,b,c) (((a)<<16)|((b)<<8)|(c))
#define LINUX_VERSION_CODE KERNEL_VERSION(7,3,11)
#define ISP_IRQ_ENABLE 0x41004
#define ISP_IRQ_CLEAR 0x41024
#define ISP_REG_40004 0x40004
#define ISP_REG_41020 0x41020
#define dev_info(...) ((void)0)
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
#define pr_debug(...) ((void)0)
#define mdelay(ms) ((void)0)
#define kzalloc(n,gfp) alloc(n)
#define spin_lock_init(l) (*(l)=0)
#define spin_lock_irq(l) do { assert(!*(l)); *(l)=1; } while(0)
#define spin_unlock_irq(l) do { assert(*(l)); *(l)=0; } while(0)
#define spin_lock_irqsave(l,flags) do { (flags)=1; spin_lock_irq(l); } while(0)
#define spin_unlock_irqrestore(l,flags) do { assert(flags); spin_unlock_irq(l); } while(0)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,y) ((x)=(y))
#define mutex_init(l) ((void)0)
#define atomic_set(v,a) (*(v)=(a))
#define atomic_read(v) (*(v))
#define INIT_LIST_HEAD(l) ((void)0)
#define INIT_WORK(w,f) (*(w)=1)
#define pci_get_drvdata(p) ((p)->data)
#define pci_set_drvdata(p,d) ((p)->data=(d))
#define pci_disable_link_state(...) ((void)0)
#define pci_set_master(p) assert(s.enabled)
#define pci_resource_start(p,b) ((b)/2)
#define pci_resource_len(p,b) 4096
#define dma_set_mask_and_coherent(p,b) ((fault==DMA || ((b)==64 && fault==DMA64)) ? -EIO : 0)
#define DMA_BIT_MASK(m) (m)
#define dma_set_coherent_mask(...) ((void)0)
#define FTHD_S2_REG_WRITE(...) assert(s.mapped==7)
#define FTHD_ISP_REG_WRITE(v,a) isp_write((v),(a))
#define FTHD_ISP_REG_READ(a) (++s.reads, fault==POWERDOWN ? 0 : 0x8042006)
#define request_irq(...) get(&s.irq,IRQ)
#define fthd_hw_s2_init_pcie_link(d) ((fault==LINK) ? -EIO : 0)
#define fthd_hw_s2_preinit_ddr_controller_soc(d) ((void)0)
#define fthd_hw_s2_init_ddr_controller_soc(d) ((fault==DDR) ? -EIO : 0)
#define fthd_ddr_verify_mem(...) 0
#define fthd_ddr_phy_save_regs(d) ((void)0)
#define fthd_isp_cmd_start(d) command(START)
#define fthd_isp_cmd_print_enable(d,v) command(PRINT)
#define fthd_isp_cmd_camera_config(d) command(CONFIG)
#define fthd_isp_cmd_channel_info(d) command(INFO)
#define fthd_isp_cmd_channel_camera_config(d) command(RESOLUTION)
#define fthd_isp_cmd_set_loadfile(d) command(LOAD)
#define fthd_isp_cmd_stop(d) do { assert(s.isp && s.irq && s.mask && s.cfg); ++s.stops; } while (0)
#define fthd_isp_cmd_powerdown(d) do { assert(s.isp && s.irq && s.mask && s.cfg); ++s.powerdowns; } while (0)
#define isp_free_set_file(d) ((void)0)
#define isp_mem_destroy(p) ((void)0)
#define isp_free_mem(d) ((void)0)
#define isp_init(d) get(&s.isp,ISP)
#define fthd_v4l2_register(d) get(&s.video,VIDEO)
#define fthd_v4l2_unregister(d) drop(&s.video)
#define fthd_debugfs_init(d) get(&s.debug,DEBUG)
#define fthd_debugfs_exit(d) drop(&s.debug)
#define pci_enable_device(d) get(&s.enabled,ENABLE)
#define pci_disable_device(d) drop(&s.enabled)
#define pci_enable_msi(d) get(&s.msi,MSI)
#define pci_disable_msi(d) drop(&s.msi)
static int pci_request_region(struct pci_dev *p,int b,const char *name)
{
    int i=b/2;
    assert(s.enabled && !(s.req & (1<<i)));
    if(fault==S2_IO+i) return -EBUSY;
    s.req |= 1<<i;
    return 0;
}
static void pci_release_region(struct pci_dev *p,int b)
{
    int i=b/2;
    assert(s.req & (1<<i));
    assert(!(s.mapped & (1<<i)));
    s.req &= ~(1<<i);
}
static void *ioremap(unsigned long i,unsigned long len)
{
    assert(i<3 && s.req==7 && !(s.mapped & (1<<i)));
    if(maps & (1<<i)) return NULL;
    s.mapped |= 1<<i;
    return s.reg+i;
}
static void iounmap(int *map)
{
    int i=map-s.reg;
    assert(!s.irq && !s.msi && s.drained==s.freed && !s.isp && !s.buf && i>=0 && i<3 && s.mapped & (1<<i));
    s.mapped &= ~(1<<i);
}
static void free_irq(int irq,struct fthd_private *p)
{
    assert(s.msi && s.mapped==7 && p==&s.priv);
    assert(s.priv.io_lock==0 && s.freed==s.drained && s.obj);
    if (UPDATED || !s.isp) assert(!s.mask && !s.cfg);
    else assert(s.mask==0xf8 && s.cfg==0x200);
    event("free_irq");
    s.at_free_mask=s.mask;
    s.at_free_cfg=s.cfg;
    ++s.freed;
    drop(&s.irq);
}
static void cancel_work_sync(int *w)
{
    assert(!s.irq && w==&s.priv.irq_work && *w && !s.priv.io_lock && s.drained+1==s.freed);
    if (UPDATED) assert(!s.mask && !s.cfg);
    ++s.drained;
    event("drain");
}
static void isp_write(unsigned int v,int addr)
{
    assert(s.mapped==7);
    if(addr==ISP_IRQ_ENABLE) {
        ++s.mask_writes;
        if (v) {
            assert(s.isp && s.irq && s.msi && !s.mask && !s.cfg);
            ++s.initialised;
        }
        if (!v && s.irq) assert(UPDATED && s.isp && s.mask==0xf8);
        s.mask=v;
        if(!v) event("ISP-mask");
    }
}
static void pci_write_config_dword(struct pci_dev *p,int addr,unsigned int v)
{
    assert(addr==0x94 && s.mapped==7);
    ++s.cfg_writes;
    if (v) assert(s.isp && s.irq && s.msi && s.mask==0xf8);
    if (!v && s.irq) assert(UPDATED && s.isp && !s.mask && s.cfg==0x200);
    s.cfg=v;
    if(!v) event("PCI-mask");
}
static void isp_free_channel_info(struct fthd_private *d)
{
    assert(!s.irq && s.freed==s.drained && s.drained && !s.mask);
    if (UPDATED) assert(!s.cfg);
    event("ISP-release");
    drop(&s.isp);
}
static int command(enum failure f)
{
    assert(s.irq && s.isp && s.mask==0xf8 && s.cfg==0x200);
    return f==fault ? -EIO : 0;
}
#include "callbacks.inc"

static void clean(struct pci_dev *p)
{
    assert(!s.priv.io_lock && s.drained==s.freed);
    // ISP uninit also clears ISP_IRQ_ENABLE while resetting the hardware.
    assert(s.mask_writes==s.initialised*(3+UPDATED) && s.cfg_writes==s.initialised*(2+UPDATED));
    assert(!s.obj && !s.buf && !s.enabled && !s.req);
    assert(!s.mapped && !s.msi && !s.irq && !s.video && !s.debug);
    assert(!s.isp && !s.cfg && !s.mask && !p->data);
}
static void report(const char *label)
{
    printf("  %s: %s| at free_irq ISP_IRQ_ENABLE=%#x, PCI[0x94]=%#x\n",
           label,s.log,s.at_free_mask,s.at_free_cfg);
}

static void trial(enum failure fail,int missed,int resume)
{
    struct pci_dev p={0};
    memset(&s,0,sizeof(s));
    fault=OK;
    maps=0;
    if(resume) {
        assert(fthd_pci_probe(&p,NULL)==0);
        s.priv.users=1;
        assert(fthd_pci_suspend(&p,0)==-EBUSY && p.data && s.video);
        assert(s.irq && s.mask==0xf8 && s.cfg==0x200 && !s.drained);
        s.priv.users=0;
        assert(fthd_pci_suspend(&p,0)==0);
        clean(&p);
        memset(&s,0,sizeof(s));
    }
    maps=missed;
    fault=fail;
    int ret=resume ? fthd_pci_resume(&p) : fthd_pci_probe(&p,NULL);
    if(!maps && (fail==OK || fail>=DMA64)) {
        assert(!ret && p.data==&s.priv && s.video && s.debug);
        assert(s.priv.dma_mask==(fail==DMA64 ? 32 : 64));
        fthd_pci_remove(&p);
        clean(&p);
        assert(s.reads==(fail==POWERDOWN ? 100 : 1));
        assert(s.stops==1 && s.powerdowns==1);
        if(fail==OK && !resume) report("normal remove");
        if(fail==POWERDOWN && !resume) report("remove, powerdown timeout");
        return;
    }
    assert(ret==(maps || fail==PRIVATE || fail==IOMMU ? -ENOMEM :
                fail>=S2_IO && fail<=ISP_IO ? -EBUSY : -EIO));
    if(!maps && fail>=DMA)
        assert(s.freed==1 && s.drained==1);
    if(maps || fail<START)
        assert(!s.initialised && !s.mask_writes && !s.cfg_writes);
    assert(s.stops==(fail==VIDEO || fail==DEBUG) && s.powerdowns==s.stops);
    if(fail>=START && fail<=DEBUG) {
        assert(s.at_free_mask==(!UPDATED ? 0xf8 : 0));
        assert(s.at_free_cfg==(!UPDATED ? 0x200 : 0));
        if(fail==START && !resume) report("start error");
    }
    clean(&p);
    if(resume) {
        fthd_pci_remove(&p);
        clean(&p);
        assert(!fthd_pci_suspend(&p,0));
        clean(&p);
        fault=OK;
        maps=0;
        assert(!fthd_pci_resume(&p));
        assert(s.video && p.data==&s.priv);
        fthd_pci_remove(&p);
        clean(&p);
    }
}
static void alternating_failures(void)
{
    // Reuse one device over failed and successful resumes, preserving all
    // resource counters and driver data across callbacks.
    struct pci_dev p={0};
    static const enum failure errors[]={DMA,IOMMU,LINK,DDR,ISP,START,VIDEO,DEBUG};
    memset(&s,0,sizeof(s));
    maps=0;
    fault=OK;
    assert(!fthd_pci_probe(&p,NULL));
    for (unsigned int i=0; i<sizeof(errors)/sizeof(*errors); ++i) {
        s.log[0]=0;
        assert(!fthd_pci_suspend(&p,0));
        clean(&p);
        fault=errors[i];
        assert(fthd_pci_resume(&p)<0);
        clean(&p);
        assert(!fthd_pci_suspend(&p,0));
        clean(&p);
        fault=OK;
        assert(!fthd_pci_resume(&p));
        assert(s.irq && s.video && p.data && s.mask==0xf8 && s.cfg==0x200);
    }
    fthd_pci_remove(&p);
    clean(&p);
    assert(s.freed==17 && s.drained==17);
    puts("  PASS one PCI device across eight failed resumes and eight retries.");
}
int main(void)
{
    for(int resume=0; resume<=1; ++resume) {
        for(int i=OK; i<=POWERDOWN; ++i) trial(i,0,resume);
        for(int m=1; m<=7; ++m) trial(OK,m,resume);
    }
    alternating_failures();
    puts("  PASS no interrupt-control writes on early failure, including after IRQ registration.");
    printf("  %d fault cases (%d sites + 7 nonempty ioremap failure combinations) x probe/resume.\n",
           DEBUG+7,DEBUG);
    puts("  Includes a synthetic fatal return at the set-file boundary (normally non-fatal).");
    puts("  PCI resources balanced. Null-state remove, suspend and retry passed after every failed resume.");
    puts(UPDATED ? "  PASS mask writes precede free_irq, drain precedes resource release."
                  : "  Control: enable values still present at free_irq on start error and remove.");
    puts("  Additional controls passed: success, -EBUSY for open user, 32-bit DMA fallback, optional resolution failure,"
         " remove after firmware powerdown timeout. Printed IRQ order is a register-write trace only.");
}
