// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Dreambox One / Two DVB Adapter + Dual Si21832 + Xilinx TS-MUX FPGA + G12B TS Demux Driver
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
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>

#include <media/dvbdev.h>
#include <media/dvb_demux.h>
#include <media/dmxdev.h>
#include <media/dvb_frontend.h>

#include "si2183.h"

DVB_DEFINE_MOD_OPT_ADAPTER_NR(adapter_nr);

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

struct dreambox_dvb_dev {
struct dvb_adapter adapter;
struct dvb_demux demux[2];
struct dmxdev dmxdev[2];
struct dvb_frontend *fe[2];
struct i2c_adapter *i2c;
struct gpio_desc *reset_gpiod;
struct clk *clk_demux;
struct clk *clk_parser;
void __iomem *dmx_regs;
struct dream_ts_ch ts_ch[2];
struct task_struct *ts_thread;
};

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

	wp = readl(c->afifo); if (wp == c->buf_base && readl(c->afifo + 0x08) >= c->buf_base) wp = readl(c->afifo + 0x08);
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
struct dreambox_dvb_dev *dvb = data;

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

static int dreambox_fpga_tsmux_write(struct i2c_adapter *adap, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = {
		.addr  = 0x21,
		.flags = 0,
		.len   = sizeof(buf),
		.buf   = buf,
	};
	int ret;

	if (!adap)
		return -ENODEV;

	ret = i2c_transfer(adap, &msg, 1);
	if (ret != 1) {
		pr_warn("si2183_dev: FPGA 0x21 write reg=0x%02x val=0x%02x err=%d\n",
			reg, val, ret);
		return ret < 0 ? ret : -EIO;
	}
	return 0;
}

static bool force_fpga_tsmux;
module_param(force_fpga_tsmux, bool, 0644);
MODULE_PARM_DESC(force_fpga_tsmux, "Force I2C 0x21 tsmux init even if DONE=0");

static void dreambox_fpga_tsmux_init(struct i2c_adapter *adap, bool done)
{
	int ret;

	if (!adap || !done)
		return;

	/* Clock-Gate aus tsmux_ci_clk_notify (meson64.ko @ 0xe0d0) */
	ret = dreambox_fpga_tsmux_write(adap, 0x34, 0x00);
	pr_info("si2183_dev: FPGA 0x21 tsmux init ret=%d (adap=%s)\n",
		ret, dev_name(&adap->dev));
}

static void dreambox_program_fpga(struct device *dev, struct i2c_adapter *adap)
{
	const struct firmware *fw = NULL;
	void __iomem *periphs;
	u32 en_n, out, in = 0;
	int i, b, timeout;

	if (request_firmware(&fw, "dreamtwo_fpga.bin", dev) < 0 || !fw || fw->size < 1000) {
		pr_warn("si2183_dev: dreamtwo_fpga.bin not found\n");
		if (fw)
			release_firmware(fw);
		return;
	}

	periphs = ioremap(0xff634400, 0x90);
	if (!periphs) {
		release_firmware(fw);
		return;
	}

	/* G12A/G12B periphs GPIOH bank (word indices 9/10/11 * 4 -> 0x2e4/0x2e8/0x2ec) */
#define GPIOH_EN_N_OFF	0x64
#define GPIOH_OUT_OFF	0x68
#define GPIOH_IN_OFF	0x6c

	en_n = readl(periphs + GPIOH_EN_N_OFF);
	en_n |= BIT(5) | BIT(6) | BIT(8);
	en_n &= ~(BIT(4) | BIT(7));
	writel(en_n, periphs + GPIOH_EN_N_OFF);

	out = readl(periphs + GPIOH_OUT_OFF);
	out &= ~(BIT(4) | BIT(7) | BIT(8));
	writel(out, periphs + GPIOH_OUT_OFF);

	pr_info("si2183_dev: FPGA pre-reset EN_N=0x%08x OUT=0x%08x IN=0x%08x\n",
		readl(periphs + GPIOH_EN_N_OFF),
		readl(periphs + GPIOH_OUT_OFF),
		readl(periphs + GPIOH_IN_OFF));

	/* Pull GPIOH_8 LOW (open-drain) for 50ms to reset / power-cycle FPGA */
	en_n &= ~BIT(8);
	writel(en_n, periphs + GPIOH_EN_N_OFF);
	msleep(50);
	pr_info("si2183_dev: FPGA low-hold IN=0x%08x (INIT_B=%d)\n",
		readl(periphs + GPIOH_IN_OFF),
		!!(readl(periphs + GPIOH_IN_OFF) & BIT(6)));

	/* Release GPIOH_8 to Hi-Z (open-drain pull-up -> VCC_5V ON / PROG_B=1) */
	en_n |= BIT(8);
	writel(en_n, periphs + GPIOH_EN_N_OFF);
	msleep(20);

	for (timeout = 1000; timeout > 0; timeout--) {
		if (readl(periphs + GPIOH_IN_OFF) & BIT(6))
			break;
		udelay(50);
	}
	pr_info("si2183_dev: FPGA post-release rem=%d IN=0x%08x (INIT_B=%d)\n",
		timeout,
		readl(periphs + GPIOH_IN_OFF),
		!!(readl(periphs + GPIOH_IN_OFF) & BIT(6)));

	/* Slave-serial shift bitstream MSB first: BIT(4)=DIN, BIT(7)=CCLK */
	/* Ensure DIN (BIT(4)) and CCLK (BIT(7)) are outputs before shifting */
	en_n &= ~(BIT(4) | BIT(7));
	writel(en_n, periphs + GPIOH_EN_N_OFF);

	for (i = 0; i < fw->size; i++) {
		u8 byte = fw->data[i];
		for (b = 7; b >= 0; b--) {
			u32 lo = (out & ~(BIT(4) | BIT(7))) | ((byte & (1 << b)) ? BIT(4) : 0);
			writel(lo, periphs + GPIOH_OUT_OFF);
			ndelay(200);
			writel(lo | BIT(7), periphs + GPIOH_OUT_OFF);
			ndelay(200);
		}
	}

	/* 64 extra startup clock cycles */
	for (b = 0; b < 64; b++) {
		u32 lo = (out & ~(BIT(4) | BIT(7))) | BIT(4);
		writel(lo, periphs + GPIOH_OUT_OFF);
		ndelay(200);
		writel(lo | BIT(7), periphs + GPIOH_OUT_OFF);
		ndelay(200);
	}

	/* Release DIN & CCLK to input, keep GPIOH_8 Hi-Z (VCC_5V ON!) */
	en_n |= BIT(4) | BIT(5) | BIT(6) | BIT(7) | BIT(8);
	writel(en_n, periphs + GPIOH_EN_N_OFF);

	for (timeout = 500; timeout > 0; timeout--) {
		in = readl(periphs + GPIOH_IN_OFF);
		if (in & BIT(5))
			break;
		msleep(1);
	}

#undef GPIOH_IN_OFF
#undef GPIOH_OUT_OFF
#undef GPIOH_EN_N_OFF

	iounmap(periphs);
	release_firmware(fw);

	pr_info("si2183_dev: Xilinx FPGA Open-Drain GPIOH finished (DONE=%d, GPIOH_IN=0x%08x)\n",
		!!(in & BIT(5)), in);

	dreambox_fpga_tsmux_init(adap, !!(in & BIT(5)) || force_fpga_tsmux);
}

static void dreambox_init_ts_hw(struct dreambox_dvb_dev *dvb)
{
	{
		void __iomem *pwm = ioremap(0xffd19000, 0x10);
		if (pwm) {
			writel(0x000b000c, pwm + 0x04);
			writel(0x000c0003, pwm + 0x08);
			iounmap(pwm);
		}
	}

void __iomem *ao = ioremap(0xff800000, 0x100);
void __iomem *px = ioremap(0xff6346c0, 0x40);

if (ao) {
writel((readl(ao + 0x14) & 0x00ffffff) | 0x44000000, ao + 0x14);
writel((readl(ao + 0x18) & 0xf000f000) | 0x03330444, ao + 0x18);
iounmap(ao);
}
if (px) {
writel(0x11113333, px + 0x10);
iounmap(px);
}

void *v0 = (void *)__get_free_pages(GFP_KERNEL | GFP_DMA32 | __GFP_ZERO, get_order(0x100000));
void *v1 = (void *)__get_free_pages(GFP_KERNEL | GFP_DMA32 | __GFP_ZERO, get_order(0x100000));
u32 dma0 = v0 ? (u32)virt_to_phys(v0) : 0;
u32 dma1 = v1 ? (u32)virt_to_phys(v1) : 0;

dvb->dmx_regs = ioremap(0xffd06000, 0x400);
if (dvb->dmx_regs) {
writel(0x0000f000, dvb->dmx_regs + 0x08);
writel(0x0000807f, dvb->dmx_regs + 0x88);
writel(0x0000807f, dvb->dmx_regs + 0x1c8);
writel(readl(dvb->dmx_regs + 0x10) | 0x402, dvb->dmx_regs + 0x10);
if (dma0)
writel((u32)dma0, dvb->dmx_regs + 0x184);
writel(0x000a1010, dvb->dmx_regs + 0x194);
writel(readl(dvb->dmx_regs + 0x3c8) | 0x20, dvb->dmx_regs + 0x3c8);
}

dvb->ts_ch[0].id = 0;
dvb->ts_ch[0].afifo_phys = 0xffd0a000;
dvb->ts_ch[0].afifo = ioremap(0xffd0a000, 0x20);
dvb->ts_ch[0].dmx = &dvb->demux[0];
if (dvb->ts_ch[0].afifo && v0 && dma0) {
dvb->ts_ch[0].dma_vaddr = v0;
dvb->ts_ch[0].buf_base = (u32)dma0;
dvb->ts_ch[0].buf_size = 0x100000;
dvb->ts_ch[0].last_wp = (u32)dma0;
writel((u32)dma0, dvb->ts_ch[0].afifo + 0x00);
writel(0x00602000, dvb->ts_ch[0].afifo + 0x04);
writel(0x00202000, dvb->ts_ch[0].afifo + 0x04);
writel(0x00302000, dvb->ts_ch[0].afifo + 0x04);
writel(0x00200000, dvb->ts_ch[0].afifo + 0x08);
writel(0x00300000, dvb->ts_ch[0].afifo + 0x08);
writel(0x0002f3ff, dvb->ts_ch[0].afifo + 0x0c);
writel(0x01b00000, dvb->ts_ch[0].afifo + 0x08);
pr_info("si2183_dev: ASYNCFIFO_0 exact G12B DMA @ 0x%08x (1MB)\n", (u32)dma0);
}

dvb->ts_ch[1].id = 1;
dvb->ts_ch[1].afifo_phys = 0xffd09000;
dvb->ts_ch[1].afifo = ioremap(0xffd09000, 0x20);
dvb->ts_ch[1].dmx = &dvb->demux[1];
if (dvb->ts_ch[1].afifo && v1 && dma1) {
dvb->ts_ch[1].dma_vaddr = v1;
dvb->ts_ch[1].buf_base = (u32)dma1;
dvb->ts_ch[1].buf_size = 0x100000;
dvb->ts_ch[1].last_wp = (u32)dma1;
writel((u32)dma1, dvb->ts_ch[1].afifo + 0x00);
writel(0x00602000, dvb->ts_ch[1].afifo + 0x04);
writel(0x00202000, dvb->ts_ch[1].afifo + 0x04);
writel(0x00302000, dvb->ts_ch[1].afifo + 0x04);
writel(0x00200000, dvb->ts_ch[1].afifo + 0x08);
writel(0x00300000, dvb->ts_ch[1].afifo + 0x08);
writel(0x0002f3ff, dvb->ts_ch[1].afifo + 0x0c);
writel(0x01300000, dvb->ts_ch[1].afifo + 0x08);
pr_info("si2183_dev: ASYNCFIFO_1 exact G12B DMA @ 0x%08x (1MB)\n", (u32)dma1);
}

dvb->ts_thread = kthread_run(dream_afifo_thread, dvb, "dream_ts_poll");
}

static int match_periphs_gpio(struct gpio_chip *gc, const void *data)
{
return gc->ngpio >= 80;
}

static int match_aobus_gpio(struct gpio_chip *gc, const void *data)
{
return gc->label && strstr(gc->label, "aobus");
}

static struct gpio_desc *dreambox_get_reset_gpio(void)
{
struct gpio_device *gdev_p = gpio_device_find(NULL, match_periphs_gpio);
struct gpio_device *gdev_ao = gpio_device_find(NULL, match_aobus_gpio);
struct gpio_chip *gc;
struct gpio_desc *pwr, *rst_a7 = NULL, *rst_ao11 = NULL;

if (gdev_p) {
gc = gpio_device_get_chip(gdev_p);
pwr = gpiochip_request_own_desc(gc, 49, "dreambox-dvb-pwr",
GPIO_ACTIVE_HIGH, GPIOD_OUT_HIGH);
rst_a7 = gpiochip_request_own_desc(gc, 56, "dreambox-dvb-reset-a7",
   GPIO_ACTIVE_HIGH, GPIOD_OUT_LOW);
gpio_device_put(gdev_p);
}
if (gdev_ao) {
gc = gpio_device_get_chip(gdev_ao);
rst_ao11 = gpiochip_request_own_desc(gc, 11, "dreambox-dvb-reset-ao11",
     GPIO_ACTIVE_HIGH, GPIOD_OUT_LOW);
gpio_device_put(gdev_ao);
}
msleep(100);
if (!IS_ERR_OR_NULL(rst_a7))
gpiod_set_value_cansleep(rst_a7, 1);
if (!IS_ERR_OR_NULL(rst_ao11))
gpiod_set_value_cansleep(rst_ao11, 1);
msleep(50);
return IS_ERR_OR_NULL(rst_a7) ? NULL : rst_a7;
}

static int dreambox_dvb_probe(struct platform_device *pdev)
{
struct dreambox_dvb_dev *dvb;
struct i2c_adapter *adap = NULL;
int i, ret;

for (i = 0; i < 8; i++) {
struct i2c_adapter *cand = i2c_get_adapter(i);
if (!cand)
continue;
if (cand->dev.parent && strstr(dev_name(cand->dev.parent), "ffd1c000")) {
adap = cand;
break;
}
i2c_put_adapter(cand);
}
if (!adap) {
dev_err(&pdev->dev, "could not find i2c3 (ffd1c000.i2c)\n");
return -EPROBE_DEFER;
}

dvb = devm_kzalloc(&pdev->dev, sizeof(*dvb), GFP_KERNEL);
if (!dvb) {
i2c_put_adapter(adap);
return -ENOMEM;
}
dvb->i2c = adap;

	dvb->clk_demux = devm_clk_get_optional_enabled(&pdev->dev, "demux");
	dev_info(&pdev->dev, "clk_demux=%ld\n", IS_ERR(dvb->clk_demux) ? PTR_ERR(dvb->clk_demux) : (long)(dvb->clk_demux != NULL));
	dvb->clk_parser = devm_clk_get_optional_enabled(&pdev->dev, "parser");
	dev_info(&pdev->dev, "clk_parser=%ld\n", IS_ERR(dvb->clk_parser) ? PTR_ERR(dvb->clk_parser) : (long)(dvb->clk_parser != NULL));

dvb->reset_gpiod = dreambox_get_reset_gpio();

ret = dvb_register_adapter(&dvb->adapter, "Dreambox Dual DVB",
   THIS_MODULE, &pdev->dev, adapter_nr);
if (ret < 0) {
i2c_put_adapter(adap);
return ret;
}

for (i = 0; i < 2; i++) {
struct si2183_config cfg = {
.frontend_num = i,
.reset_gpiod = dvb->reset_gpiod,
};

dvb->demux[i].dmx.capabilities = DMX_TS_FILTERING | DMX_SECTION_FILTERING;
dvb->demux[i].priv = dvb;
dvb->demux[i].filternum = 256;
dvb->demux[i].feednum = 256;
dvb->demux[i].start_feed = dreambox_start_feed;
dvb->demux[i].stop_feed = dreambox_stop_feed;

ret = dvb_dmx_init(&dvb->demux[i]);
if (ret < 0)
goto err_unreg;

dvb->dmxdev[i].filternum = 256;
dvb->dmxdev[i].demux = &dvb->demux[i].dmx;
ret = dvb_dmxdev_init(&dvb->dmxdev[i], &dvb->adapter);
if (ret < 0)
goto err_unreg;

dvb->fe[i] = si2183_attach(&cfg, adap);
if (dvb->fe[i]) {
dvb->fe[i]->id = i;
ret = dvb_register_frontend(&dvb->adapter, dvb->fe[i]);
if (ret < 0) {
dvb_frontend_detach(dvb->fe[i]);
dvb->fe[i] = NULL;
}
}
}

dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	dvb->adapter.device = &pdev->dev;
	dreambox_init_ts_hw(dvb);
	dreambox_program_fpga(&pdev->dev, adap);
platform_set_drvdata(pdev, dvb);
dev_info(&pdev->dev, "Dreambox DVB adapter + Xilinx FPGA + G12B TS demux registered (/dev/dvb/adapter%d)\n",
 dvb->adapter.num);
return 0;

err_unreg:
dvb_unregister_adapter(&dvb->adapter);
i2c_put_adapter(adap);
return ret;
}

static void dreambox_dvb_remove(struct platform_device *pdev)
{
struct dreambox_dvb_dev *dvb = platform_get_drvdata(pdev);
int i;

if (!dvb)
return;

if (!IS_ERR_OR_NULL(dvb->ts_thread))
kthread_stop(dvb->ts_thread);
for (i = 0; i < 2; i++) {
if (dvb->ts_ch[i].dma_vaddr)
free_pages((unsigned long)dvb->ts_ch[i].dma_vaddr, get_order(0x100000));
if (dvb->ts_ch[i].afifo)
iounmap(dvb->ts_ch[i].afifo);
}
if (dvb->dmx_regs)
iounmap(dvb->dmx_regs);

for (i = 1; i >= 0; i--) {
if (dvb->fe[i]) {
dvb_unregister_frontend(dvb->fe[i]);
}
dvb_dmxdev_release(&dvb->dmxdev[i]);
dvb_dmx_release(&dvb->demux[i]);
}
dvb_unregister_adapter(&dvb->adapter);
if (dvb->reset_gpiod)
gpiochip_free_own_desc(dvb->reset_gpiod);
i2c_put_adapter(dvb->i2c);
}

static const struct of_device_id dreambox_dvb_of_match[] = {
{ .compatible = "dream,dvb-nim" },
{ }
};
MODULE_DEVICE_TABLE(of, dreambox_dvb_of_match);

static struct platform_driver dreambox_dvb_driver = {
.probe  = dreambox_dvb_probe,
.remove = dreambox_dvb_remove,
.driver = {
.name = "dreambox-dvb-si2183",
.of_match_table = dreambox_dvb_of_match,
},
};

module_platform_driver(dreambox_dvb_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Emanuel Strobel <emanuel@ihad.tv>");
MODULE_DESCRIPTION("Dreambox One/Two Dual Si21832 + RDA5816SD + LNBH26 + Xilinx FPGA + G12B TS DVB Driver");
