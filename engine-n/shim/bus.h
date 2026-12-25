/* The bus inside the chip. The names are those of Linux (GPL-2.0), the code behind them is ours (Bus.c). */
#ifndef WAB_BUS_H
#define WAB_BUS_H
struct platform_device; struct mtd_info; struct bcma_device; struct bcma_bus;
struct gpio_chip { int unused; };
#define CONFIG_BCMA_DRIVER_PCI 1
#include "regs/ids.h"
#include "regs/bcma_regs.h"
#include "regs/bcma_driver_chipcommon.h"
#include "regs/bcma_driver_pci.h"
#include "regs/ssb_regs.h"
#include "regs/sprom.h"

enum bcma_hosttype { BCMA_HOSTTYPE_PCI, BCMA_HOSTTYPE_SDIO, BCMA_HOSTTYPE_SOC };
enum bcma_clkmode { BCMA_CLKMODE_FAST, BCMA_CLKMODE_DYNAMIC };
struct bcma_chipinfo { u16 id; u8 rev, pkg; };
struct bcma_boardinfo { u16 vendor, type; };
struct bcma_device_id { u16 manuf, id; u8 rev, class; };
struct bcma_device {
	struct bcma_bus *bus;
	struct bcma_device_id id;
	struct device dev, *dma_dev;
	unsigned int irq;
	u8 core_index, core_unit;
	u32 addr, wrap;
	void *drvdata;
};
struct bcma_bus {
	void *host;			/* the platform */
	volatile u8 *mmio;		/* BAR0 */
	enum bcma_hosttype hosttype;
	struct pci_dev *host_pci;
	struct bcma_device *mapped_core;
	struct bcma_device core[12];
	u8 nr_cores;
	struct bcma_chipinfo chipinfo;
	struct bcma_boardinfo boardinfo;
	struct bcma_drv_cc drv_cc;
	struct bcma_drv_pci drv_pci[1];
	struct ssb_sprom sprom;
};
/* a register of a core (Bus.c finds the window it is in) */
u16 wabn_read16(struct bcma_device *c, u16 offset);
u32 wabn_read32(struct bcma_device *c, u16 offset);
void wabn_write16(struct bcma_device *c, u16 offset, u16 v);
void wabn_write32(struct bcma_device *c, u16 offset, u32 v);
#define bcma_read16(c, o) wabn_read16(c, o)
#define bcma_read32(c, o) wabn_read32(c, o)
#define bcma_write16(c, o, v) wabn_write16(c, o, (u16)(v))
#define bcma_write32(c, o, v) wabn_write32(c, o, (u32)(v))
#define bcma_mask32(c, o, m) bcma_write32(c, o, bcma_read32(c, o) & (m))
#define bcma_set32(c, o, s) bcma_write32(c, o, bcma_read32(c, o) | (s))
#define bcma_maskset32(c, o, m, s) bcma_write32(c, o, (bcma_read32(c, o) & (m)) | (s))
#define bcma_mask16(c, o, m) bcma_write16(c, o, bcma_read16(c, o) & (m))
#define bcma_set16(c, o, s) bcma_write16(c, o, bcma_read16(c, o) | (s))
#define bcma_maskset16(c, o, m, s) bcma_write16(c, o, (bcma_read16(c, o) & (m)) | (s))
u32 bcma_aread32(struct bcma_device *c, u16 offset);
void bcma_awrite32(struct bcma_device *c, u16 offset, u32 v);
#define bcma_get_drvdata(c) ((c)->drvdata)
#define bcma_set_drvdata(c, p) ((c)->drvdata = (p))
struct bcma_device *bcma_find_core_unit(struct bcma_bus *bus, u16 id, u8 unit);
#define bcma_find_core(b, id) bcma_find_core_unit(b, id, 0)
bool bcma_core_is_enabled(struct bcma_device *c);
void bcma_core_disable(struct bcma_device *c, u32 flags);
int bcma_core_enable(struct bcma_device *c, u32 flags);
void bcma_core_set_clockmode(struct bcma_device *c, enum bcma_clkmode mode);
void bcma_core_pci_power_save(struct bcma_bus *bus, bool up);
void bcma_host_pci_up(struct bcma_bus *bus);
void bcma_host_pci_down(struct bcma_bus *bus);
int bcma_host_pci_irq_ctl(struct bcma_bus *bus, struct bcma_device *c, bool enable);
#define dma_alloc_coherent(d, n, b, f) wabn_dma_alloc(wabn_host, n, b)
#define dma_free_coherent(d, n, p, b) wabn_dma_free(wabn_host, p, n, b)
#define dma_set_mask(d, m) 0
extern void *wabn_host;
int wabn_bus_attach(struct bcma_bus *bus);
#endif
