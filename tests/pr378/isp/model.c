// SPDX-License-Identifier: GPL-2.0-only
/* PR #378 ISP boot and cleanup checks. No kernel, PCI or firmware required. */
#include <assert.h>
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
struct pci_dev { int dev; struct resource resource[3]; };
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
static struct firmware image, calibration;
static struct state {
	const char *model, *setfile;
	int allocated, fail_at, reservations, reserve_fail, open, live;
	int acquired, released, started, resets, rings, first, second, handshake;
	int misaligned, missing_fw, missing_set, missing_channel, set_error, commands;
	int writes, bounds, active, queue_wrapped, shared_reply_fail;
	u32 count, queue, heap, shared_addr, request_size;
	int replies;
	size_t next;
	void *object[128], *shared;
	struct resource *region[128];
} s;

static void setup(void)
{
	s = (struct state){.model="MacBook10,1", .setfile="facetimehd/1675_01XX.dat", .count=7, .request_size=1024, .queue=44864, .heap=0x300000};
	d = (struct fthd_private){.pdev=&p,.sensor_id0=5,.sensor_id1=0x9774};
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
		else {s.resets++; s.active=0;}
	}
	if (reg==ISP_REG_41020) s.second|=2;
}
static u32 read_reg(u32 reg)
{
	switch(reg) {
	case ISP_IRQ_STATUS: return ((s.second&2)?s.second&1:s.first)?0:0x10;
	case ISP_FW_CHAN_CTRL: return s.second&2 ? 0x800000 : s.count;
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
	s.commands++;
	return s.set_error?-EIO:0;
}
static u32 read_shared(u32 off)
{
	if (off==FTHD_RINGBUF_REQUEST_SIZE) return s.request_size;
	if (off==FTHD_RINGBUF_ADDRESS_FLAGS) return s.shared_addr;
	return 0;
}
static int fthd_channel_ringbuf_send(struct fthd_private *priv, struct fw_channel *ch,
                                    u32 addr,u32 len,u32 res,u32 *entry)
{
	assert(ch==d.channel_shared_malloc);
	assert((addr && addr==s.shared_addr) || !addr);
	s.replies++;
	return s.shared_reply_fail?-EAGAIN:0;
}
#include "functions.inc"

/* Each case represents a fresh probe. Discard leftovers only after counting them. */
static int cases;
static void finish(void)
{
	assert(s.released==s.acquired);
	assert(!d.channels && !d.num_channels);
	assert(!s.active);
	assert(s.resets==s.started);
	for (int i=1; i<=s.allocated; i++) free(s.object[i]);
	cases++;
}
static void cleaned(void)
{
	assert(!s.live && !s.open);
	finish();
}
static void failed(int err)
{
	int ret=isp_init(&d);
	assert(ret==err);
	cleaned();
}

static void successful(void)
{
	assert(!isp_init(&d));
	assert(s.rings==7 && d.channel_io && d.num_channels==s.count);
	assert(s.released==1 && s.acquired==1 && s.writes==1 && !s.bounds);
	assert(s.active && s.started==1 && s.open==4);
	assert(d.heap && d.heap->size==(s.heap<4096?4096:s.heap));
	assert(d.ipc_queue && d.ipc_queue->size==s.queue+1);
	assert(d.fw_args && d.fw_args->size==sizeof(struct isp_fw_args));
}
static void shutdown_clean(void)
{
	assert(!isp_uninit(&d));
	assert(s.live==0 && s.open==s.live);
	assert(!d.channels && d.num_channels==0);
	finish();
}
static void test_allocations(void)
{
	int before=cases, leaked=0;
	setup();
	successful();
	int n=s.allocated;
	int reserves=s.reservations;
	assert(n==20 && reserves==4);
	shutdown_clean();
	printf("  normal shutdown: %d live reservations, %d live objects, num_channels=%d\n",
	       s.open,s.live,d.num_channels);
	for (int i=1; i<=n; i++) {
		setup();
		s.fail_at=i;
		failed(-ENOMEM);
		leaked+=(s.live || s.open);
	}
	printf("  %d host allocation failures checked, %d with resources outstanding (root, firmware, queue, heap, args, channel table, channels, names)\n",
	       cases-before-1,leaked);
	for (int i=1; i<=reserves; i++) {
		setup();
		s.reserve_fail=i;
		failed(-ENOMEM);
	}
	puts("  4 resource reservation failures, all returned -ENOMEM, no resources retained");
}
static void test_boot(void)
{
	setup(); s.first=1; failed(-EIO);
	setup(); s.second=1; failed(-EIO);
	setup(); s.handshake=1; failed(-EIO);
	setup(); s.count=0; failed(-EINVAL);
	setup(); s.count=33; failed(-EIO);
	setup(); s.missing_channel=1; failed(-ENOMEM);
	setup(); s.count=32; successful(); shutdown_clean();
	setup(); s.heap=1; successful(); shutdown_clean();
	setup(); s.heap=0x400000; successful(); shutdown_clean();
	setup(); s.heap=0x400001; failed(-ENOMEM);
	setup(); s.queue=UINT32_MAX; failed(-ENOMEM);
	assert(s.queue_wrapped==1);
	puts("  queue size + 1 wrapped to zero, model rejected the zero-length reservation");
	puts("  handshake timeouts, channel count limits, missing channel, heap limits matched expectations");
	setup();
	s.heap=0;
	assert(!isp_init(&d));
	assert(!s.rings && !d.channel_io && !d.channels && !d.num_channels);
	puts("  Known on both revisions: zero heap returned success, 0 rings initialised, no IO channel");
	assert(!isp_uninit(&d));
	assert(s.live==0 && s.live==s.open);
	finish();
}
static void test_firmware(void)
{
	setup(); s.missing_fw=1; failed(-ENOENT);
	assert(!s.acquired && !s.writes && !s.started);
	setup(); successful(); shutdown_clean();
	puts("  firmware missing returned -ENOENT, fresh init with firmware succeeded");
	setup(); s.misaligned=1; failed(-EBUSY);
	assert(!s.writes && s.released==1 && s.acquired==1);
	setup();
	assert(isp_load_firmware(&d)==-ENOMEM);
	assert(s.released==1 && s.acquired==1 && !s.writes);
	cleaned();
	puts("  missing reservation and misalignment, both firmware handles released");
	setup();
	image.size=FTHD_MEM_FW_SIZE;
	successful();
	shutdown_clean();
	setup(); image.size=FTHD_MEM_FW_SIZE+1;
	failed(-EFBIG);
	assert(!s.writes && !s.started);
	puts("  firmware 8 MiB accepted, 8 MiB + 1 returned -EFBIG before copy");
}
static void test_calibration(void)
{
	const char *modes[]={"loaded","absent","command error","no sensor match","allocation failure","reservation failure"};
	for (int i=0; i<6; ++i) {
		setup();
		successful();
		switch(i) {
		case 1: s.missing_set=1; break;
		case 2: s.set_error=1; break;
		case 3: d.sensor_id1=0; break;
		case 4: s.fail_at=s.allocated+1; break;
		case 5: s.reserve_fail=s.reservations+1; break;
		}
		assert(!fthd_isp_cmd_set_loadfile(&d));
		assert(s.commands==(i==0 || i==2) && !!d.set_file==!!s.commands);
		assert(s.acquired==1+(i!=1 && i!=3) && s.released==s.acquired);
		shutdown_clean();
		printf("  calibration %s: return 0, commands %d, released %d/%d firmware handles\n",
		       modes[i],s.commands,s.released,s.acquired);
	}
}
static void calibration_variants(void)
{
    for (int i=0; i<2; i++) {
        setup();
        successful();
        s.model=i ? "MacBookAir7,2" : "MacBookPro12,1";
        s.setfile=i ? "facetimehd/1771_01XX.dat" : "facetimehd/1871_01XX.dat";
        d.sensor_id1=0x9770;
        assert(!fthd_isp_cmd_set_loadfile(&d));
        assert(s.commands==1 && d.set_file && s.acquired==2 && s.released==2);
        printf("  calibration selection model %s with simulated sensor 0x9770, id0 5 -> %s\n",s.model,s.setfile);
        shutdown_clean();
    }
}
/* Exercise one handler invocation at a time. The IRQ suite checks retries. */
static void test_shared_errors(void)
{
	for (int i=0; i<3; i++) {
		setup();
		successful();
		int live=s.live;
		if (i==0) s.request_size=0;
		if (i==1) s.fail_at=s.allocated+1;
		if (i==2) s.reserve_fail=s.reservations+1;
#if UPDATED
		int ret=sharedmalloc_handler(&d,d.channel_shared_malloc,0);
		assert(ret==(i==0 ? -EINVAL : -ENOMEM));
#else
		sharedmalloc_handler(&d,d.channel_shared_malloc,0);
#endif
		assert(!s.replies && !s.shared && !s.shared_addr && s.open==4 && s.live==live);
		assert(s.allocated==20+(i!=0) && s.reservations==4+(i==2));
		shutdown_clean();
	}
	puts(UPDATED ? "  SHAREDMALLOC returned -EINVAL (zero size) and -ENOMEM (host and reservation failures), no replies"
	             : "  Control: SHAREDMALLOC handler returns void on all three failures, no replies");
}
static void test_shared(void)
{
	for (int i=0; i<3; i++) {
		setup();
		successful();
		s.shared_reply_fail=i==2;
		sharedmalloc_handler(&d,d.channel_shared_malloc,0);
		assert(s.shared && s.open==5 && s.replies==1);
		if (i==0) {
			sharedmalloc_handler(&d,d.channel_shared_malloc,0);
			assert(s.open==4 && s.replies==2);
			shutdown_clean();
			puts("  shared allocation with firmware free: released");
		} else {
			assert(!isp_uninit(&d));
			assert(s.live==1 && s.live==s.open);
			printf("  Known on both revisions: %s: %d live reservation(s) including 1 shared allocation after uninit\n",
			       i==1?"no firmware free":"stubbed reply error",s.open);
			finish();
		}
	}
}

int main(void)
{
	test_allocations();
	test_firmware();
	test_boot();
	test_calibration();
	calibration_variants();
	test_shared_errors();
	test_shared();
	printf("  %d model cases matched expected behaviour, including known gaps\n",cases);
	return 0;
}
