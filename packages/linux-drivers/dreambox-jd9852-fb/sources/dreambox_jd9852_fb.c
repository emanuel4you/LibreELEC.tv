// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/fb.h>
#include <linux/vmalloc.h>
#include <linux/kthread.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include "dreambox_logo.h"

#define CLKID_MIPI_DSI_HOST    18
#define CLKID_MIPI_DSI_PHY     31
#define CLKID_MIPI_DSI_PXCLK   270

#define DSI_BASE_ADDR          0xffd07000
#define DSI_MODE_CFG           0x34
#define DSI_CMD_MODE_CFG       0x68
#define DSI_GEN_HDR            0x6c
#define DSI_GEN_PLD_DATA       0x70
#define DSI_CMD_PKT_STATUS     0x74
#define DSI_LPCLK_CTRL         0x94

#define GEN_CMD_FULL           BIT(1)
#define GEN_PLD_W_FULL         BIT(3)

#define LCD_W                  240
#define LCD_H                  86
#define LCD_STRIDE             (LCD_W * 2)
#define LCD_FB_SIZE            (LCD_STRIDE * LCD_H)

static void __iomem *dsi_base;
static struct fb_info *fb_info;
static u8 *shadow_buf;
static struct task_struct *refresh_thread;
static struct clk *clk_host, *clk_phy, *clk_px;
static struct proc_dir_entry *proc_progress;

static struct clk *get_meson_clk(struct device_node *np, u32 id)
{
    struct of_phandle_args clkspec = {
        .np = np,
        .args_count = 1,
        .args = { id },
    };
    return of_clk_get_from_provider(&clkspec);
}

static inline void dsi_wait_pld(void)
{
    int t = 10000;
    while ((readl(dsi_base + DSI_CMD_PKT_STATUS) & GEN_PLD_W_FULL) && --t)
        cpu_relax();
}

static inline void dsi_wait_cmd(void)
{
    int t = 10000;
    while ((readl(dsi_base + DSI_CMD_PKT_STATUS) & GEN_CMD_FULL) && --t)
        cpu_relax();
}

static void dsi_send_short(u8 dt, u8 p0, u8 p1)
{
    u32 hdr = ((u32)p1 << 16) | ((u32)p0 << 8) | dt;
    dsi_wait_cmd();
    writel(hdr, dsi_base + DSI_GEN_HDR);
}

static void dsi_send_long(u8 dt, const u8 *data, u16 len)
{
    u32 word, hdr;
    int i, j, n = (len + 3) / 4;

    for (i = 0; i < n; i++) {
        word = 0;
        for (j = 0; j < 4 && (i * 4 + j) < len; j++)
            word |= ((u32)data[i * 4 + j]) << (j * 8);
        dsi_wait_pld();
        writel(word, dsi_base + DSI_GEN_PLD_DATA);
    }

    dsi_wait_cmd();
    hdr = ((u32)len << 8) | dt;
    writel(hdr, dsi_base + DSI_GEN_HDR);
}

static void jd9852_push_frame(const u8 *fb, bool force)
{
    u8 row_buf[LCD_STRIDE + 1];
    u8 raset[5] = { 0x2b, 0x00, 0x00, 0x00, LCD_H - 1 };
    int panel_y, x;

    for (panel_y = 0; panel_y < LCD_H; panel_y++) {
        int src_y = (LCD_H - 1) - panel_y;
        const u16 *src_px = (const u16 *)(fb + src_y * LCD_STRIDE);
        u8 *dst = shadow_buf + src_y * LCD_STRIDE;
        u16 *out_px = (u16 *)&row_buf[1];

        if (!force && !memcmp(src_px, dst, LCD_STRIDE))
            continue;

        raset[2] = panel_y;
        raset[4] = panel_y;
        dsi_send_long(0x39, raset, sizeof(raset));

        row_buf[0] = 0x2c; /* RAMWR */
        for (x = 0; x < LCD_W; x++) {
            u16 px = src_px[x];
            out_px[x] = ((px & 0x001f) << 11) | (px & 0x07e0) | ((px & 0xf800) >> 11);
        }

        dsi_send_long(0x39, row_buf, LCD_STRIDE + 1);
        memcpy(dst, src_px, LCD_STRIDE);
    }
}

static int jd9852_thread_fn(void *data)
{
    jd9852_push_frame(fb_info->screen_base, true);

    while (!kthread_should_stop()) {
        jd9852_push_frame(fb_info->screen_base, false);
        msleep(33);
    }
    return 0;
}

static ssize_t progress_proc_write(struct file *file, const char __user *buf,
                   size_t count, loff_t *ppos)
{
    char kbuf[16];
    unsigned long val;
    u16 *px;
    int bar_w, x, y;

    if (!fb_info || !fb_info->screen_base)
        return -EINVAL;

    if (count >= sizeof(kbuf))
        count = sizeof(kbuf) - 1;
    if (copy_from_user(kbuf, buf, count))
        return -EFAULT;
    kbuf[count] = '\0';

    if (kstrtoul(kbuf, 10, &val))
        return count;
    if (val > 100)
        val = 100;

    memcpy(fb_info->screen_base, dreambox_boot_logo, LCD_FB_SIZE);
    px = (u16 *)fb_info->screen_base;
    bar_w = (val * 223) / 100;

    for (y = 54; y < 63; y++) {
        for (x = 9; x < 9 + bar_w; x++)
            px[y * LCD_W + x] = 0xcf00;
    }

    return count;
}

static const struct proc_ops progress_proc_ops = {
    .proc_write = progress_proc_write,
};

static const struct fb_ops jd9852_fb_ops = {
    .owner = THIS_MODULE,
    .fb_read = fb_sys_read,
    .fb_write = fb_sys_write,
    .fb_fillrect = sys_fillrect,
    .fb_copyarea = sys_copyarea,
    .fb_imageblit = sys_imageblit,
};

static int __init jd9852_fb_init(void)
{
    struct device_node *clk_np;
    u8 *vmem;
    u8 caset[5] = { 0x2a, 0x00, 0x00, 0x00, LCD_W - 1 };
    int ret;

    if (!of_machine_is_compatible("dream,dreambox-two"))
        return -ENODEV;

    clk_np = of_find_compatible_node(NULL, NULL, "amlogic,g12b-clkc");
    if (!clk_np)
        return -ENODEV;

    clk_host = get_meson_clk(clk_np, CLKID_MIPI_DSI_HOST);
    clk_phy = get_meson_clk(clk_np, CLKID_MIPI_DSI_PHY);
    clk_px = get_meson_clk(clk_np, CLKID_MIPI_DSI_PXCLK);
    of_node_put(clk_np);

    if (!IS_ERR(clk_host))
        clk_prepare_enable(clk_host);
    if (!IS_ERR(clk_phy))
        clk_prepare_enable(clk_phy);
    if (!IS_ERR(clk_px))
        clk_prepare_enable(clk_px);

    dsi_base = ioremap(DSI_BASE_ADDR, 0x200);
    if (!dsi_base) {
        ret = -ENOMEM;
        goto err_clk;
    }

    writel(0x1, dsi_base + DSI_LPCLK_CTRL);
    writel(0x0, dsi_base + DSI_CMD_MODE_CFG);
    writel(0x1, dsi_base + DSI_MODE_CFG);
    mdelay(5);

    dsi_send_short(0x05, 0x11, 0x00);
    msleep(120);
    dsi_send_short(0x05, 0x29, 0x00);
    msleep(20);
    dsi_send_short(0x15, 0x3a, 0x55);
    dsi_send_long(0x39, caset, sizeof(caset));

    vmem = vzalloc(LCD_FB_SIZE);
    shadow_buf = vzalloc(LCD_FB_SIZE);
    if (!vmem || !shadow_buf) {
        ret = -ENOMEM;
        goto err_free;
    }

    memcpy(vmem, dreambox_boot_logo, LCD_FB_SIZE);

    fb_info = framebuffer_alloc(0, NULL);
    if (!fb_info) {
        ret = -ENOMEM;
        goto err_free;
    }

    fb_info->fbops = &jd9852_fb_ops;
    fb_info->flags = FBINFO_VIRTFB;
    fb_info->screen_base = (char __iomem *)vmem;
    fb_info->screen_size = LCD_FB_SIZE;

    strscpy(fb_info->fix.id, "dreambox-lcd", sizeof(fb_info->fix.id));
    fb_info->fix.type = FB_TYPE_PACKED_PIXELS;
    fb_info->fix.visual = FB_VISUAL_TRUECOLOR;
    fb_info->fix.line_length = LCD_STRIDE;
    fb_info->fix.smem_len = PAGE_ALIGN(LCD_FB_SIZE);
    fb_info->fix.accel = FB_ACCEL_NONE;

    fb_info->var.xres = LCD_W;
    fb_info->var.yres = LCD_H;
    fb_info->var.xres_virtual = LCD_W;
    fb_info->var.yres_virtual = LCD_H;
    fb_info->var.bits_per_pixel = 16;
    fb_info->var.red.offset = 11;
    fb_info->var.red.length = 5;
    fb_info->var.green.offset = 5;
    fb_info->var.green.length = 6;
    fb_info->var.blue.offset = 0;
    fb_info->var.blue.length = 5;

    ret = register_framebuffer(fb_info);
    if (ret < 0) {
        framebuffer_release(fb_info);
        goto err_free;
    }

    proc_progress = proc_create("progress", 0644, NULL, &progress_proc_ops);
    refresh_thread = kthread_run(jd9852_thread_fn, NULL, "jd9852_fb");
    return 0;

err_free:
    vfree(shadow_buf);
    vfree(vmem);
    iounmap(dsi_base);
err_clk:
    if (!IS_ERR_OR_NULL(clk_px)) {
        clk_disable_unprepare(clk_px);
        clk_put(clk_px);
    }
    if (!IS_ERR_OR_NULL(clk_phy)) {
        clk_disable_unprepare(clk_phy);
        clk_put(clk_phy);
    }
    if (!IS_ERR_OR_NULL(clk_host)) {
        clk_disable_unprepare(clk_host);
        clk_put(clk_host);
    }
    return ret;
}

static void __exit jd9852_fb_exit(void)
{
    if (proc_progress)
        proc_remove(proc_progress);
    if (refresh_thread)
        kthread_stop(refresh_thread);
    if (fb_info) {
        void *vmem = fb_info->screen_base;
        unregister_framebuffer(fb_info);
        framebuffer_release(fb_info);
        vfree(vmem);
    }
    vfree(shadow_buf);
    if (dsi_base)
        iounmap(dsi_base);
    if (!IS_ERR_OR_NULL(clk_px)) {
        clk_disable_unprepare(clk_px);
        clk_put(clk_px);
    }
    if (!IS_ERR_OR_NULL(clk_phy)) {
        clk_disable_unprepare(clk_phy);
        clk_put(clk_phy);
    }
    if (!IS_ERR_OR_NULL(clk_host)) {
        clk_disable_unprepare(clk_host);
        clk_put(clk_host);
    }
}

module_init(jd9852_fb_init);
module_exit(jd9852_fb_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Dreambox Two JD9852 240x86 Command-Mode Framebuffer");
