// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Dreambox One / Two Xilinx FPGA TS-MUX & G12B Hardware TS Demux Driver
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>
#include <linux/firmware.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>

#include <media/dvbdev.h>
#include <media/dvb_demux.h>
#include <media/dmxdev.h>

#include "dreambox_dvb_fpga.h"

DVB_DEFINE_MOD_OPT_ADAPTER_NR(adapter_nr);

#define FPGA_I2C_ADDR 0x21
#define FPGA_REG_ID 0xff
#define FPGA_MAGIC_ID 0x47
#define FPGA_REG_KEY_BASE 0x80
#define FPGA_REG_STATUS 0x88
#define FPGA_REG_CLKGATE 0x34

/* G12B PERIPHS offsets relative to 0xff634400 */
#define GPIOX_EN_N_OFF 0x7c
#define GPIOX_OUT_OFF 0x80
#define PERIPHS_PIN_MUX_4_OFF 0x2d0
#define AO_RTI_PIN_MUX0_OFF	0x14
#define AO_RTI_PIN_MUX1_OFF	0x18

struct dream_ts_ch {
int id;
u32 afifo_phys;
void __iomem *afifo;
void *dma_vaddr;
u32 buf_base;
u32 buf_size;
u32 last_wp;
u8 carry[376];
int carry_len;
struct dvb_demux *dmx;
};

struct dreambox_fpga_dev {
struct dvb_adapter adapter;
struct dvb_demux demux[2];
struct dmxdev dmxdev[2];
struct i2c_adapter *i2c;
struct clk *clk_demux;
struct clk *clk_parser;
void __iomem *dmx_regs;
struct dream_ts_ch ts_ch[2];
struct task_struct *ts_thread;
bool fpga_ready;
};

static struct dreambox_fpga_dev *g_fpga;

struct dvb_adapter *dreambox_dvb_get_adapter(void)
{
return g_fpga ? &g_fpga->adapter : NULL;
}
EXPORT_SYMBOL_GPL(dreambox_dvb_get_adapter);

struct i2c_adapter *dreambox_dvb_get_i2c(void)
{
return g_fpga ? g_fpga->i2c : NULL;
}
EXPORT_SYMBOL_GPL(dreambox_dvb_get_i2c);

bool dreambox_fpga_is_ready(void)
{
return g_fpga ? g_fpga->fpga_ready : false;
}
EXPORT_SYMBOL_GPL(dreambox_fpga_is_ready);

int dreambox_fpga_writereg(u8 reg, u8 val)
{
u8 buf[2] = { reg, val };
struct i2c_msg msg = {
.addr  = FPGA_I2C_ADDR,
.flags = 0,
.len   = sizeof(buf),
.buf   = buf,
};
int ret;

if (!g_fpga || !g_fpga->i2c)
return -ENODEV;

ret = i2c_transfer(g_fpga->i2c, &msg, 1);
if (ret != 1)
return ret < 0 ? ret : -EIO;
return 0;
}
EXPORT_SYMBOL_GPL(dreambox_fpga_writereg);

int dreambox_fpga_readreg(u8 reg, u8 *val)
{
struct i2c_msg msgs[2] = {
{
.addr  = FPGA_I2C_ADDR,
.flags = 0,
.len   = 1,
.buf   = &reg,
},
{
.addr  = FPGA_I2C_ADDR,
.flags = I2C_M_RD,
.len   = 1,
.buf   = val,
},
};
int ret;

if (!g_fpga || !g_fpga->i2c || !val)
return -ENODEV;

ret = i2c_transfer(g_fpga->i2c, msgs, 2);
if (ret != 2)
return ret < 0 ? ret : -EIO;
return 0;
}
EXPORT_SYMBOL_GPL(dreambox_fpga_readreg);

static int dreambox_start_feed(struct dvb_demux_feed *feed)
{
return 0;
}

static int dreambox_stop_feed(struct dvb_demux_feed *feed)
{
return 0;
}

static void feed_bytes(struct dream_ts_ch *c, const u8 *data, u32 len)
{
u32 i = 0;

if (!c->dmx)
return;

if (c->carry_len > 0) {
while (i < len && c->carry_len < 188)
c->carry[c->carry_len++] = data[i++];
if (c->carry_len == 188) {
if (c->carry[0] == 0x47) {
dvb_dmx_swfilter_packets(c->dmx, c->carry, 1);
c->carry_len = 0;
} else {
int s;
for (s = 1; s < 188; s++) {
if (c->carry[s] == 0x47) {
memmove(c->carry, c->carry + s, 188 - s);
c->carry_len = 188 - s;
break;
}
}
if (s == 188)
c->carry_len = 0;
}
}
}

while (i < len) {
u32 run = 0;
if (data[i] != 0x47) {
i++;
continue;
}
while (i + (run + 1) * 188 <= len && data[i + run * 188] == 0x47)
run++;
if (run > 0) {
dvb_dmx_swfilter_packets(c->dmx, data + i, run);
i += run * 188;
} else {
c->carry_len = len - i;
memcpy(c->carry, data + i, c->carry_len);
break;
}
}
}

static void *map_cma_wc(u32 phys, size_t size)
{
int npages = size >> PAGE_SHIFT;
struct page **pages = kmalloc_array(npages, sizeof(struct page *), GFP_KERNEL);
void *v;
int i;

if (!pages)
return NULL;
for (i = 0; i < npages; i++)
pages[i] = pfn_to_page((phys >> PAGE_SHIFT) + i);
v = vmap(pages, npages, VM_MAP, pgprot_writecombine(PAGE_KERNEL));
kfree(pages);
return v;
}

static void push_wc_range(struct dream_ts_ch *c, u32 start, u32 len)
{
u32 off = start - c->buf_base;
if (!c->dma_vaddr || off + len > 0x100000)
return;
rmb();
feed_bytes(c, (const u8 *)c->dma_vaddr + off, len);
}

static void poll_one_ch(struct dream_ts_ch *c)
{
u32 wp;

if (!c->afifo || !c->dma_vaddr || !c->buf_base || !c->buf_size)
return;

if (c->id == 1 && (readl(c->afifo + 4) & 0x20000000))
writel(readl(c->afifo + 4) & ~0x20000000, c->afifo + 4);

wp = readl(c->afifo);
if (wp == c->buf_base && readl(c->afifo + 0x08) >= c->buf_base)
wp = readl(c->afifo + 0x08);
if (wp < c->buf_base || wp >= c->buf_base + c->buf_size)
return;

if (wp != c->last_wp) {
if (wp > c->last_wp) {
push_wc_range(c, c->last_wp, wp - c->last_wp);
} else {
u32 end = c->buf_base + c->buf_size;
if (end > c->last_wp)
push_wc_range(c, c->last_wp, end - c->last_wp);
if (wp > c->buf_base)
push_wc_range(c, c->buf_base, wp - c->buf_base);
}
c->last_wp = wp;
}
}

static int dream_afifo_thread(void *data)
{
struct dreambox_fpga_dev *dvb = data;

while (!kthread_should_stop()) {
if (dvb->dmx_regs && ((readl(dvb->dmx_regs + 0x3cc) & 6) != 6 ||
      readl(dvb->dmx_regs + 0x3d0) != 0x3fff3fff ||
      readl(dvb->dmx_regs + 0x1c4) != 0x0000a000 ||
      readl(dvb->dmx_regs + 0x234) != 0x8000ffff)) {
writel(0x00058084, dvb->dmx_regs + 0x3c0);
writel(0x7700bb47, dvb->dmx_regs + 0x3c4);
writel(0x030009c4, dvb->dmx_regs + 0x3c8);
writel(readl(dvb->dmx_regs + 0x3cc) | 0x00000006, dvb->dmx_regs + 0x3cc);
writel(0x3fff3fff, dvb->dmx_regs + 0x3d0);
writel(0x00000969, dvb->dmx_regs + 0x3fc);
writel(0x0000104d, dvb->dmx_regs + 0xb8);
writel(0x00000b3e, dvb->dmx_regs + 0x1f8);
writel(0x0000a000, dvb->dmx_regs + 0x1c4);
writel(0x8000ffff, dvb->dmx_regs + 0x234);
}
poll_one_ch(&dvb->ts_ch[0]);
poll_one_ch(&dvb->ts_ch[1]);
usleep_range(2000, 3000);
}
return 0;
}

static bool dreambox_program_fpga(struct device *dev)
{
	static const u8 default_key[8] = {
		0xaa, 0x8a, 0x60, 0xb7, 0x13, 0x56, 0x49, 0x4c
	};
	const struct firmware *fw = NULL;
	void __iomem *periphs, *pwm_ef;
	u32 old_mux, out_base;
	u8 id = 0, st = 0;
	int attempt, i, b, done_before, done_after;
	const int gpio_pwr  = 512 + 56; /* GPIOA_7 */
	const int gpio_done = 512 + 70; /* GPIOX_5 */
	const int gpio_din  = 512 + 75; /* GPIOX_10 */
	const int gpio_cclk = 512 + 76; /* GPIOX_11 */

	periphs = ioremap(0xff634400, 0x300);
	if (!periphs)
		return false;

	/* Configure PWM_F (0xffd19000) + GPIOH_5 (0x2ec bits 20..23 = 4) exactly like DreamOS */
	pwm_ef = ioremap(0xffd19000, 0x20);
	if (pwm_ef) {
		writel(0x2d2d2ab7U, pwm_ef + 0x04);
		writel(0x00808003U, pwm_ef + 0x08);
		iounmap(pwm_ef);
	}
	writel((readl(periphs + 0x2ec) & ~0x00f00000U) | 0x00400000U, periphs + 0x2ec);

	/* Pulse GPIOA_7 HIGH -> LOW -> HIGH, then release to input like DreamOS */
	if (gpio_request(gpio_pwr, "fpga_pwr") == 0) {
		gpio_direction_output(gpio_pwr, 1);
		usleep_range(1000, 1500);
		gpio_set_value(gpio_pwr, 0);
		usleep_range(1000, 1500);
		gpio_set_value(gpio_pwr, 1);
		usleep_range(1000, 1500);
		gpio_direction_input(gpio_pwr);
		gpio_free(gpio_pwr);
	}
	msleep(20);

	if (dreambox_fpga_readreg(FPGA_REG_ID, &id) == 0 && id == FPGA_MAGIC_ID) {
		dev_info(dev, "Xilinx FPGA already programmed (id=0x%02x)\n", id);
		iounmap(periphs);
		goto unlock_fpga;
	}

	if (request_firmware(&fw, "dreamtwo_fpga.bin", dev) < 0 || !fw || fw->size < 1000) {
		dev_err(dev, "dreamtwo_fpga.bin not found\n");
		if (fw)
			release_firmware(fw);
		iounmap(periphs);
		return false;
	}

	for (attempt = 1; attempt <= 2; attempt++) {
		old_mux = readl(periphs + 0x2d0) & 0x0000ff00U;

		if (gpio_request(gpio_din, "fpga_din") == 0)
			gpio_direction_output(gpio_din, 0);
		if (gpio_request(gpio_cclk, "fpga_cclk") == 0)
			gpio_direction_output(gpio_cclk, 0);

		/* Exact dm_prog_fgpa @ 0xf178..0xf1c8 sequence with RX ACK readback */
		{ u8 c = 0x02; dreambox_fp_send_tlv(0xf0, &c, 1); }
		{ u8 c = 0x03; dreambox_fp_send_tlv(0xf0, &c, 1); }
		{ u8 c = 0x01; dreambox_fp_send_tlv(0xf0, &c, 1); }
		msleep(100);

		done_before = -1;
		if (gpio_request(gpio_done, "fpga_done") == 0) {
			gpio_direction_input(gpio_done);
			done_before = gpio_get_value(gpio_done);
			gpio_free(gpio_done);
		}

		/* Slave-Serial MSB-first upload on GPIOX_OUT (0x84): BIT(10)=DIN, BIT(11)=CCLK */
		out_base = readl(periphs + 0x84) & ~(BIT(10) | BIT(11));
		for (i = 0; i < fw->size; i++) {
			u8 byte = fw->data[i];
			for (b = 7; b >= 0; b--) {
				u32 lo = out_base | ((byte & (1 << b)) ? BIT(10) : 0);
				writel(lo, periphs + 0x84);
				writel(lo | BIT(11), periphs + 0x84);
			}
			if ((i & 0x3fff) == 0)
				cond_resched();
		}
		writel(out_base | BIT(10) | BIT(11), periphs + 0x84);

		/* Release frontprocessor FPGA config bus & restore GPIOX_10/11 pinmux */
		{ u8 c = 0x03; dreambox_fp_send_tlv(0xf0, &c, 1); }
		gpio_free(gpio_din);
		gpio_free(gpio_cclk);
		writel((readl(periphs + 0x2d0) & ~0x0000ff00U) | old_mux, periphs + 0x2d0);

		done_after = -1;
		if (gpio_request(gpio_done, "fpga_done") == 0) {
			gpio_direction_input(gpio_done);
			done_after = gpio_get_value(gpio_done);
			gpio_free(gpio_done);
		}

		{
			int r_i2c = -EIO;
			for (i = 0; i < 5; i++) {
				msleep(15);
				r_i2c = dreambox_fpga_readreg(FPGA_REG_ID, &id);
				if (r_i2c == 0 && id == FPGA_MAGIC_ID)
					break;
			}
			dev_info(dev, "Xilinx FPGA attempt %d: size=%zu done_before=%d done_after=%d i2c_ret=%d id=0x%02x\n",
				 attempt, fw->size, done_before, done_after, r_i2c, id);
		}
		if (id == FPGA_MAGIC_ID)
			break;
	}

	iounmap(periphs);
	release_firmware(fw);

	if (id != FPGA_MAGIC_ID) {
		dev_err(dev, "Xilinx FPGA failed to respond with 0x47 on I2C 0x21\n");
		return false;
	}

unlock_fpga:
	dreambox_fpga_readreg(FPGA_REG_STATUS, &st);
	if (!(st & 0x01)) {
		for (i = 0; i < 8; i++)
			dreambox_fpga_writereg(FPGA_REG_KEY_BASE + i, default_key[i]);
		usleep_range(2000, 4000);
		dreambox_fpga_readreg(FPGA_REG_STATUS, &st);
	}
	dreambox_fpga_writereg(FPGA_REG_CLKGATE, 0x00);
	dreambox_fpga_writereg(0x00, 0x00);
	dreambox_fpga_writereg(0x01, 0x01);
	dreambox_fpga_writereg(0x02, 0x00);
	dreambox_fpga_writereg(0x34, 0x00);
	dev_info(dev, "Xilinx FPGA ready: id=0x%02x status=0x%02x (unlocked=%d)\n",
		 id, st, !!(st & 0x01));
	return true;
}

static void dreambox_g12b_tsdemux_init(struct device *dev, struct dreambox_fpga_dev *dvb)
{
void __iomem *ao, *px, *hiu;
u32 fifo_phys[2] = { 0xff602800, 0xff602840 };
int i;

ao = ioremap(0xff800000, 0x100);
if (ao) {
/* Preserve GPIOAO_11 (wifi32k, 0x0000f000) while configuring TSIN_AO on GPIOAO_8..10 */
writel((readl(ao + AO_RTI_PIN_MUX0_OFF) & 0x00000000) | 0x44102211,
       ao + AO_RTI_PIN_MUX0_OFF);
writel((readl(ao + AO_RTI_PIN_MUX1_OFF) & 0xf000f000) |
       (readl(ao + AO_RTI_PIN_MUX1_OFF) & 0x0000f000) | 0x03330444,
       ao + AO_RTI_PIN_MUX1_OFF);
iounmap(ao);
}

px = ioremap(0xff6346c0, 0x40);
if (px) {
writel(0x11113333, px + 0x10);
iounmap(px);
}

hiu = ioremap(0xff63c000, 0x400);
if (hiu) {
writel(readl(hiu + 0x148) | BIT(8) | BIT(9) | BIT(22) | BIT(17) | BIT(24) | BIT(25),
       hiu + 0x148);
writel(readl(hiu + 0x154) | BIT(1) | BIT(3), hiu + 0x154);
writel(0x00000105, hiu + 0x25c);
iounmap(hiu);
}

dvb->dmx_regs = ioremap(0xff600000, 0x3000);
if (!dvb->dmx_regs)
return;

writel(0x00058084, dvb->dmx_regs + 0x3c0);
writel(0x7700bb47, dvb->dmx_regs + 0x3c4);
writel(0x030009c4, dvb->dmx_regs + 0x3c8);
writel(0x00000006, dvb->dmx_regs + 0x3cc);
writel(0x3fff3fff, dvb->dmx_regs + 0x3d0);
writel(0x00000969, dvb->dmx_regs + 0x3fc);
writel(0x0000104d, dvb->dmx_regs + 0xb8);
writel(0x00000b3e, dvb->dmx_regs + 0x1f8);
writel(0x0000a000, dvb->dmx_regs + 0x1c4);
writel(0x8000ffff, dvb->dmx_regs + 0x234);

for (i = 0; i < 2; i++) {
dma_addr_t dma_handle = 0;
void *cpu_addr = dma_alloc_coherent(dev, 0x100000, &dma_handle, GFP_KERNEL);
u32 phys = (u32)dma_handle;

if (!cpu_addr || !phys) {
dev_err(dev, "ASYNCFIFO_%d CMA allocation failed\n", i);
continue;
}
dvb->ts_ch[i].id = i;
dvb->ts_ch[i].afifo_phys = fifo_phys[i];
dvb->ts_ch[i].afifo = ioremap(fifo_phys[i], 0x40);
dvb->ts_ch[i].dma_vaddr = map_cma_wc(phys, 0x100000);
if (!dvb->ts_ch[i].dma_vaddr)
dvb->ts_ch[i].dma_vaddr = cpu_addr;
dvb->ts_ch[i].buf_base = phys;
dvb->ts_ch[i].buf_size = 0x100000;
dvb->ts_ch[i].last_wp = phys;
dvb->ts_ch[i].dmx = &dvb->demux[i];

if (dvb->ts_ch[i].afifo) {
writel(0x00000000, dvb->ts_ch[i].afifo + 0x04);
writel(phys, dvb->ts_ch[i].afifo + 0x08);
writel(phys + 0x100000 - 188, dvb->ts_ch[i].afifo + 0x0c);
writel(0x00000100, dvb->ts_ch[i].afifo + 0x10);
writel(0x00000001, dvb->ts_ch[i].afifo + 0x04);
}
dev_info(dev, "ASYNCFIFO_%d DMA @ 0x%08x (1MB)\n", i, phys);
}

dvb->ts_thread = kthread_run(dream_afifo_thread, dvb, "dream_ts_poll");
}

static int dreambox_fpga_probe(struct platform_device *pdev)
{
struct dreambox_fpga_dev *dvb;
struct i2c_adapter *adap = NULL;
int i, ret;

for (i = 0; i < 16; i++) {
struct i2c_adapter *cand = i2c_get_adapter(i);
if (!cand)
continue;
if (cand->dev.parent && strstr(dev_name(cand->dev.parent), "ffd1c000")) {
adap = cand;
break;
}
i2c_put_adapter(cand);
}
if (!adap)
return -EPROBE_DEFER;

dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));

dvb = devm_kzalloc(&pdev->dev, sizeof(*dvb), GFP_KERNEL);
if (!dvb) {
i2c_put_adapter(adap);
return -ENOMEM;
}
dvb->i2c = adap;
g_fpga = dvb;

dvb->clk_demux = devm_clk_get_optional_enabled(&pdev->dev, "demux");
dvb->clk_parser = devm_clk_get_optional_enabled(&pdev->dev, "parser");

ret = dvb_register_adapter(&dvb->adapter, "Dreambox Dual DVB",
   THIS_MODULE, &pdev->dev, adapter_nr);
if (ret < 0) {
g_fpga = NULL;
i2c_put_adapter(adap);
return ret;
}

for (i = 0; i < 2; i++) {
dvb->demux[i].dmx.capabilities = DMX_TS_FILTERING | DMX_SECTION_FILTERING;
dvb->demux[i].priv = dvb;
dvb->demux[i].filternum = 256;
dvb->demux[i].feednum = 256;
dvb->demux[i].start_feed = dreambox_start_feed;
dvb->demux[i].stop_feed = dreambox_stop_feed;
ret = dvb_dmx_init(&dvb->demux[i]);
if (ret < 0)
goto err_dmx;

dvb->dmxdev[i].filternum = 256;
dvb->dmxdev[i].demux = &dvb->demux[i].dmx;
dvb->dmxdev[i].capabilities = 0;
ret = dvb_dmxdev_init(&dvb->dmxdev[i], &dvb->adapter);
if (ret < 0) {
dvb_dmx_release(&dvb->demux[i]);
goto err_dmx;
}
}

dvb->fpga_ready = dreambox_program_fpga(&pdev->dev);
dreambox_g12b_tsdemux_init(&pdev->dev, dvb);

platform_set_drvdata(pdev, dvb);
dev_info(&pdev->dev, "Dreambox FPGA + G12B TS demux registered (/dev/dvb/adapter%d)\n",
 dvb->adapter.num);
return 0;

err_dmx:
while (--i >= 0) {
dvb_dmxdev_release(&dvb->dmxdev[i]);
dvb_dmx_release(&dvb->demux[i]);
}
dvb_unregister_adapter(&dvb->adapter);
g_fpga = NULL;
i2c_put_adapter(adap);
return ret;
}

static void dreambox_fpga_remove(struct platform_device *pdev)
{
struct dreambox_fpga_dev *dvb = platform_get_drvdata(pdev);
int i;

if (!dvb)
return;

if (dvb->ts_thread)
kthread_stop(dvb->ts_thread);

for (i = 0; i < 2; i++) {
if (dvb->ts_ch[i].afifo)
iounmap(dvb->ts_ch[i].afifo);
dvb_dmxdev_release(&dvb->dmxdev[i]);
dvb_dmx_release(&dvb->demux[i]);
}
if (dvb->dmx_regs)
iounmap(dvb->dmx_regs);

dvb_unregister_adapter(&dvb->adapter);
g_fpga = NULL;
if (dvb->i2c)
i2c_put_adapter(dvb->i2c);
}

static const struct of_device_id dreambox_fpga_of_match[] = {
{ .compatible = "dream,dvb-nim" },
{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, dreambox_fpga_of_match);

static struct platform_driver dreambox_fpga_driver = {
.driver = {
.name = "dreambox-dvb-fpga",
.of_match_table = dreambox_fpga_of_match,
},
.probe = dreambox_fpga_probe,
.remove = dreambox_fpga_remove,
};
module_platform_driver(dreambox_fpga_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Emanuel Strobel <emanuel.strobel@yahoo.com>");
MODULE_DESCRIPTION("Dreambox One/Two Xilinx FPGA TS-MUX & G12B Hardware TS Demux Driver");
