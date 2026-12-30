// SPDX-License-Identifier: GPL-2.0-only
/* PM callbacks from a temporary integration based on 851a5af. No kernel, PCI or firmware required. */
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
typedef uint32_t u32;
typedef uint16_t u16;
typedef size_t resource_size_t;
typedef int spinlock_t, wait_queue_head_t;
struct resource { const char *name; size_t start, end; };
struct device {struct fthd_private *data;};
struct pci_dev { int dev, irq; struct resource resource[3]; };
struct firmware { size_t size; const void *data; };
#include "types.inc"

#define PAGE_SIZE 4096
#define FTHD_PCI_S2_MEM 2
#define spin_lock_init(x) ((void)0)
#define init_waitqueue_head(x) ((void)0)
#define mdelay(x) ((void)0)
#define BUG_ON(x) assert(!(x))
#define pci_set_power_state(x,y) ((void)0)
#define isp_enable_sensor(d) ((void)0)
enum {DMI_SYS_VENDOR, DMI_PRODUCT_NAME};
#define dmi_get_system_info(x) ((x)==DMI_SYS_VENDOR ? "Apple Inc." : s.model)
#define dev_err(...) ((void)0)
#define dev_info(...) ((void)0)
#define dev_warn(...) ((void)0)
#define pr_debug(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define pr_err(...) ((void)0)
#define kzalloc(n,x) alloc(n)
#define kstrdup(s,x) copy_name(s)
#define FTHD_ISP_REG_READ(r) read_reg(r)
#define FTHD_ISP_REG_WRITE(v,r) write_reg(r,v)
#define FTHD_S2_MEMCPY_TOIO(a,b,n) copy_to(a,b,n)
#define FTHD_S2_MEMCPY_FROMIO(a,b,n) copy_from(a,b,n)
#define FTHD_S2_MEM_READ(n) read_shared(n)
#define CISP_CMD_CH_SET_FILE_LOAD 0x111

static struct pci_dev p;
static struct fthd_private d;
static struct device dev={&d};
static struct firmware image, calibration;
static struct state {
	const char *model, *setfile;
	int allocated, fail_at, reservations, reserve_fail, open, live;
	int acquired, released, started, resets, rings, first, second, handshake;
	int misaligned, missing_fw, missing_set, missing_channel, set_error, commands;
	int writes, bounds, active, queue_wrapped, shared_reply_fail;
	u32 count, queue, heap, shared_addr, request_size;
	int mask, cfg, irq_freed, drained, stopping, uninit, disabled;
	size_t next;
	void *object[128], *shared;
	struct resource *region[128];
} s;

static void setup(void)
{
	s = (struct state){.model="MacBook10,1", .setfile="facetimehd/1675_01XX.dat", .count=7, .request_size=1024, .queue=44864, .heap=0x300000};
	// Keep d intact across all attempts. Reset the simulator only.
	p.resource[2].end = FTHD_MEM_SIZE - 1;
	image = (struct firmware){1384*1024, &image};
	calibration = (struct firmware){4096, &calibration};
}
static void *alloc(size_t n)
{
	assert(s.allocated < 127);
	if (++s.allocated == s.fail_at) return NULL;
	void *v = calloc(1,n);
	assert(v);
	s.object[s.allocated]=v;
	s.live++;
	return v;
}
static char *copy_name(const char *str)
{
	char *v=alloc(strlen(str)+1);
	return v ? strcpy(v,str) : NULL;
}
static void kfree(void *ptr)
{
	if (!ptr) return;
	for (int i=1; i<=s.allocated; ++i) {
		if (s.object[i]!=ptr) continue;
		s.object[i]=NULL;
		free(ptr);
		s.live--;
		return;
	}
	assert(0 && "unexpected or duplicate kfree");
}
static int allocate_resource(struct resource *root, struct resource *obj, size_t n,
                             size_t lo, size_t hi, size_t align, void *fn, void *arg)
{
	assert(root==d.mem && ++s.reservations < 128);
	if (!n) s.queue_wrapped++;
	if (!n || s.reservations==s.reserve_fail) return -ENOMEM;
	s.next=(s.next+align-1)&~(align-1);
	if (s.misaligned && !s.next) s.next=align;
	if (s.next+n > hi+1) return -ENOMEM;
	obj->start=s.next;
	s.next+=n;
	obj->end=s.next-1;
	s.region[s.reservations]=obj;
	s.open++;
	return 0;
}
static void release_resource(struct resource *obj)
{
	for(int i=1; i<=s.reservations; ++i) {
		if (s.region[i]!=obj) continue;
		s.region[i]=NULL;
		s.open--;
		return;
	}
	assert(0 && "unexpected or duplicate release_resource");
}
static int request_firmware(const struct firmware **out, const char *name, int *dev)
{
	int set=strcmp(name,"facetimehd/firmware.bin")!=0;
	if (set) assert(!strcmp(name,s.setfile));
	if (set?s.missing_set:s.missing_fw) return -ENOENT;
	*out=set?&calibration:&image;
	s.acquired++;
	return 0;
}
static void release_firmware(const struct firmware *fw)
{
	assert(fw==&image || fw==&calibration);
	assert(++s.released<=s.acquired);
}
static void write_reg(u32 reg, u32 val)
{
	if (reg==ISP_REG_40004) {
		if (val) {s.started++; s.active=1;}
		else if (s.active) {assert(s.drained); s.resets++; s.active=0;}
	}
	if (reg==ISP_REG_41020 && val) s.second|=2;
	if (reg==ISP_IRQ_ENABLE) s.mask=val;
	if (reg==0xc0008 && val==0xffffffff) assert(s.drained && ++s.uninit==1);
}
static u32 read_reg(u32 reg)
{
	switch(reg) {
	case ISP_IRQ_STATUS: return ((s.second&2)?s.second&1:s.first)?0:0x10;
	case ISP_FW_CHAN_CTRL: return s.stopping ? 0x8042006 : s.second&2 ? 0x800000 : s.count;
	case ISP_FW_QUEUE_CTRL: return s.queue;
	case ISP_FW_HEAP_SIZE: return s.second&2 ? s.handshake : s.heap;
	default: assert(0);
	}
}
static void copy_to(u32 off,const void *src,size_t n)
{
	if (src==&image) {
		s.writes++;
		s.bounds+=n>FTHD_MEM_FW_SIZE;
	} else if (n==sizeof(void *)) {
		memcpy(&s.shared,src,n);
		s.shared_addr=off+64;
	}
}
static void copy_from(void *dst,u32 off,size_t n)
{
	if (n==sizeof(void *)) {
		assert(off+64==s.shared_addr);
		memcpy(dst,&s.shared,n);
		return;
	}
	struct isp_channel_info *info=dst;
	const char *names[]={"TERMINAL","DEBUG","SHAREDMALLOC","IO","BUF_H2T","BUF_T2H","IO_T2H"};
	unsigned idx=(off-0x800000)/256;
	assert(n==sizeof(*info) && idx < s.count);
	*info=(struct isp_channel_info){.size=4,.offset=0x820000+idx*0x100};
	strcpy(info->name,idx>=7 || (s.missing_channel&&idx==6)?"EXTRA":names[idx]);
}
static void fthd_channel_ringbuf_init(struct fthd_private *priv, struct fw_channel *ch)
{
	assert(ch && ch->size);
	s.rings++;
}
static int fthd_isp_cmd(struct fthd_private *priv,int op,struct isp_cmd_set_loadfile *cmd,int len,void *out)
{
	assert(op==CISP_CMD_CH_SET_FILE_LOAD && cmd->length==calibration.size);
	assert(d.set_file && d.set_file->offset==cmd->addr);
	s.commands++;
	return s.set_error?-EIO:0;
}
#define fthd_hw_s2_init_pcie_link(x) 0
#define fthd_hw_s2_preinit_ddr_controller_soc(x) ((void)0)
#define fthd_hw_s2_init_ddr_controller_soc(x) 0
#define fthd_ddr_verify_mem(...) 0
#define fthd_ddr_phy_save_regs(...) ((void)0)
#define FTHD_S2_REG_WRITE(...) ((void)0)
#define pci_write_config_dword(p,r,v) do {assert((r)==0x94);s.cfg=(v);} while(0)
#define fthd_pci_init(x) 0
#define fthd_buffer_init(x) 0
#define fthd_buffer_exit(x) assert(!s.live && !s.open && s.drained)
#define pci_disable_msi(x) assert((x)==&p && s.drained)
#define fthd_pci_release_mem(x) assert(!s.active)
#define pci_disable_device(x) assert((x)==&p && ++s.disabled==1)
#define free_irq(i,x) assert(!s.mask && !s.cfg && ++s.irq_freed==1)
#define cancel_work_sync(w) assert(s.irq_freed && ++s.drained==1)
#define fthd_isp_cmd_start(x) 0
#define fthd_isp_cmd_print_enable(x,y) 0
#define fthd_isp_cmd_camera_config(x) 0
#define fthd_isp_cmd_channel_info(x) 0
#define fthd_isp_cmd_channel_camera_config(x) ((void)0)
#define fthd_isp_cmd_stop(x) assert(s.active && s.cfg && s.mask && s.commands==1)
#define fthd_isp_cmd_powerdown(x) assert(++s.stopping==1)
#define dev_get_drvdata(x) ((x)->data)
#define atomic_read(v) (*(v))
#include "functions.inc"

static void clean(void)
{
    assert(dev.data==&d && d.pdev==&p);
    assert(!d.hw_active && !d.isp_started);
    assert(!d.set_file && !d.fw_args && !d.ipc_queue && !d.heap && !d.firmware && !d.mem);
    assert(!d.channels && !d.num_channels && !d.channel_terminal && !d.channel_io);
    assert(!d.channel_debug && !d.channel_buf_h2t && !d.channel_buf_t2h);
    assert(!d.channel_shared_malloc && !d.channel_io_t2h);
    assert(!s.active && !s.live && !s.open && s.acquired==s.released);
    assert(!s.mask && !s.cfg && s.disabled==1 && s.irq_freed==1 && s.drained==1);
    assert(s.uninit==s.started && s.resets==s.started);
}

static void attempt(int mode, int error)
{
    setup();
    if (d.sensor_id1==0x9770) {
        s.model="MacBookPro12,1";
        s.setfile="facetimehd/1871_01XX.dat";
    }
    if (mode>0 && mode<=20) s.fail_at=mode;
    if (mode>=21 && mode<=24) s.reserve_fail=mode-20;
    if (mode==25) s.missing_fw=1;
    if (mode==26) s.first=1;
    if (mode==27) s.second=1;
    if (mode==28) s.handshake=1;
    assert(fthd_runtime_resume(&dev)==error);
    if (!error) {
        assert(d.isp_started && d.hw_active && d.set_file && d.channel_io);
        assert(s.commands==1 && s.rings==7 && s.open==5 && s.acquired==2 && s.released==2);
        assert(s.mask==0xf8 && s.cfg==0x200);
        d.users=1;
        assert(fthd_runtime_suspend(&dev)==-EBUSY && d.hw_active && d.set_file);
        d.users=0;
        assert(!fthd_runtime_suspend(&dev));
        assert(s.stopping==1 && s.started==1);
    } else {
        assert(!s.commands && !s.stopping);
        assert(s.started==(mode>=3 && mode!=21 && mode!=25));
    }
    clean();
    assert(!fthd_runtime_suspend(&dev));
    clean();
}

int main(void)
{
    for (int i=0; i<2; i++) {
        d=(struct fthd_private){.pdev=&p,.sensor_id0=5,.sensor_id1=i?0x9770:0x9774};
        attempt(0,0);
        attempt(0,0);
        for (int n=1; n<=28; n++) {
            attempt(n,n<=24?-ENOMEM:n==25?-ENOENT:-EIO);
            attempt(0,0);
        }
        printf("%s (%s) simulated, same private state throughout: 30 calibrated resumes and suspends, 28 failed resumes (20 host allocation, 4 reservation, 1 missing firmware, 3 handshake) each followed by a successful retry. All tracked resources balanced and pointers cleared.\n", s.model,s.setfile);
    }
}
