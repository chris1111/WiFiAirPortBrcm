/*
 * WiFiAirPortBrcm - the bus inside the chip: which blocks there are and where, how to switch them on, the
 * clocks, the PCI Express side and the values stored in the card (its address, its antennas, its power).
 * The facts about the hardware (register numbers, bits, waiting times) were learned from Linux's bcma driver
 * (GPL-2.0; Broadcom, Michael Buesch, Hauke Mehrtens, Rafal Milecki).
 */
#include "under.h"

u32 osl_readl(volatile u32 *r);
u16 osl_readw(volatile u16 *r);
void osl_writel(u32 v, volatile u32 *r);
void osl_writew(u16 v, volatile u16 *r);
u32 osl_pci_read_config(void *osh, unsigned int offset, unsigned int size);
void osl_pci_write_config(void *osh, unsigned int offset, unsigned int size, unsigned int value);

enum { WINDOW = 0x1000 };

/* ----------------------------------------------------------------- registers */

/* The first window and the one behind it (the block's switches) are moved by two registers of the PCI
 * configuration; the PCI Express block and the common one have windows of their own. Once the card runs, the
 * movable ones stay at the Wi-Fi block: the interrupt never finds them elsewhere. */
static void move_window(struct bcma_device *c)
{
	if (c->bus->mapped_core == c)
		return;
	osl_pci_write_config(c->bus->host, BCMA_PCI_BAR0_WIN, 4, c->addr);
	osl_pci_write_config(c->bus->host, BCMA_PCI_BAR0_WIN2, 4, c->wrap);
	osl_pci_read_config(c->bus->host, BCMA_PCI_BAR0_WIN2, 4);
	c->bus->mapped_core = c;
}

static volatile u8 *place(struct bcma_device *c, u16 offset)
{
	if (c->id.id == BCMA_CORE_CHIPCOMMON)
		return c->bus->mmio + 3 * WINDOW + offset;
	if (c->id.id == BCMA_CORE_PCIE)
		return c->bus->mmio + 2 * WINDOW + offset;
	move_window(c);
	return c->bus->mmio + offset;
}

u16 wabn_read16(struct bcma_device *c, u16 offset) { return osl_readw((volatile u16 *)place(c, offset)); }
u32 wabn_read32(struct bcma_device *c, u16 offset) { return osl_readl((volatile u32 *)place(c, offset)); }
void wabn_write16(struct bcma_device *c, u16 offset, u16 v) { osl_writew(v, (volatile u16 *)place(c, offset)); }
void wabn_write32(struct bcma_device *c, u16 offset, u32 v) { osl_writel(v, (volatile u32 *)place(c, offset)); }

/* the switches of a block */
u32 bcma_aread32(struct bcma_device *c, u16 offset)
{
	move_window(c);
	return osl_readl((volatile u32 *)(c->bus->mmio + WINDOW + offset));
}

void bcma_awrite32(struct bcma_device *c, u16 offset, u32 v)
{
	move_window(c);
	osl_writel(v, (volatile u32 *)(c->bus->mmio + WINDOW + offset));
}

/* -------------------------------------------------------------- finding blocks */

/* The chip carries a list of its blocks: for each two words that name it, its connections, then addresses. */
enum { VALID = 1, TAG = 0xE, NAME = 0, PORT = 2, ADDRESS = 4, END = 0xE,
	SLAVE = 0x00, BRIDGE = 0x40, SLAVE_WRAP = 0x80, MASTER_WRAP = 0xC0 };
struct list { const volatile u32 *at, *end; };

static u32 peek(const struct list *l)
{
	return l->at < l->end ? osl_readl((volatile u32 *)l->at) : (u32)END | VALID;
}

/* the next address, if it is of this kind and port; 0: it is not */
static u32 address(struct list *l, u32 kind, u32 port)
{
	u32 e = peek(l), size;

	if (!(e & VALID) || (e & 6) != ADDRESS || (e & 0xC0) != kind || ((e >> 8) & 15) != port)
		return 0;
	l->at += e & 8 ? 2 : 1;			/* with an upper half */
	if ((e & 0x30) == 0x30) {		/* with a size of its own */
		size = peek(l);
		l->at += size & 8 ? 2 : 1;
	}
	return e & 0xFFFFF000;
}

static void skip(struct list *l)
{
	while (l->at < l->end && peek(l) != (END | VALID) && (peek(l) & (VALID | TAG)) != (NAME | VALID))
		l->at++;
}

static int find_blocks(struct bcma_bus *bus)
{
	struct list l = { (const volatile u32 *)bus->mmio, (const volatile u32 *)(bus->mmio + WINDOW) };
	u32 id, a, b, i, first, where;
	u8 number = 0;

	osl_pci_write_config(bus->host, BCMA_PCI_BAR0_WIN, 4, 0x18000000);
	id = osl_readl((volatile u32 *)(bus->mmio + BCMA_CC_ID));
	bus->chipinfo.id = id & 0xFFFF;
	bus->chipinfo.rev = (id >> 16) & 15;
	bus->chipinfo.pkg = (id >> 20) & 15;
	where = osl_readl((volatile u32 *)(bus->mmio + BCMA_CC_EROM));
	if (id == 0xFFFFFFFF || where == 0xFFFFFFFF || !where)
		return -ENODEV;
	osl_pci_write_config(bus->host, BCMA_PCI_BAR0_WIN, 4, where);

	while (peek(&l) != (END | VALID)) {
		struct bcma_device c = { .bus = bus };
		u32 masters, slaves, mwraps, swraps;

		if (((a = peek(&l)) & (VALID | TAG)) != (NAME | VALID))
			return -EIO;
		l.at++;
		if (((b = peek(&l)) & (VALID | TAG)) != (NAME | VALID))
			return -EIO;
		l.at++;
		c.id.class = (a >> 4) & 15;
		c.id.id = (a >> 8) & 0xFFF;
		c.id.manuf = a >> 20;
		c.id.rev = b >> 24;
		masters = (b >> 4) & 31, slaves = (b >> 9) & 31, mwraps = (b >> 14) & 31, swraps = (b >> 19) & 31;
		/* bridges, and what has no switches, are parts of the bus itself */
		if ((c.id.manuf == 0x43B && c.id.id == 0xFFF) || !slaves || !(mwraps + swraps)) {
			skip(&l);
			continue;
		}
		if ((peek(&l) & 7) == (ADDRESS | VALID) && (peek(&l) & 0xC0) == BRIDGE) {
			skip(&l);
			continue;
		}
		for (i = 0; i < masters; i++, l.at++)
			if ((peek(&l) & (VALID | TAG)) != (PORT | VALID))
				return -EIO;
		c.addr = address(&l, SLAVE, 0);
		if (!c.addr) {
			if (!address(&l, BRIDGE, 0))
				return -EIO;
			skip(&l);
			continue;
		}
		for (i = 0; i < slaves; i++)
			while (address(&l, SLAVE, i))
				;
		for (i = 0; i < mwraps; i++)
			while ((first = address(&l, MASTER_WRAP, i)))
				if (!c.wrap)
					c.wrap = first;
		for (i = 0; i < swraps; i++)
			while ((first = address(&l, SLAVE_WRAP, i + (slaves == 1 ? 0 : 1))))
				if (!mwraps && !c.wrap)
					c.wrap = first;
		if (bus->nr_cores >= ARRAY_SIZE(bus->core))
			return -ENOSPC;
		c.core_index = number++;
		for (i = 0; i < bus->nr_cores; i++)
			c.core_unit += bus->core[i].id.id == c.id.id;
		c.dma_dev = &bus->core[bus->nr_cores].dev;
		bus->core[bus->nr_cores++] = c;
	}
	return bus->nr_cores ? 0 : -ENODEV;
}

struct bcma_device *bcma_find_core_unit(struct bcma_bus *bus, u16 id, u8 unit)
{
	u32 i;

	for (i = 0; i < bus->nr_cores; i++)
		if (bus->core[i].id.id == id && bus->core[i].core_unit == unit)
			return &bus->core[i];
	return NULL;
}

/* --------------------------------------------------------- switching blocks */

bool bcma_core_is_enabled(struct bcma_device *c)
{
	return (bcma_aread32(c, BCMA_IOCTL) & (BCMA_IOCTL_CLK | BCMA_IOCTL_FGC)) == BCMA_IOCTL_CLK &&
	       !(bcma_aread32(c, BCMA_RESET_CTL) & BCMA_RESET_CTL_RESET);
}

static void set_switch(struct bcma_device *c, u16 offset, u32 v, u32 us)
{
	bcma_awrite32(c, offset, v);
	bcma_aread32(c, offset);
	if (us)
		wabn_delay(us);
}

void bcma_core_disable(struct bcma_device *c, u32 flags)
{
	u32 i;

	if (bcma_aread32(c, BCMA_RESET_CTL) & BCMA_RESET_CTL_RESET)
		return;
	for (i = 0; i < 300 && bcma_aread32(c, BCMA_RESET_ST); i++)
		wabn_delay(10);
	set_switch(c, BCMA_RESET_CTL, BCMA_RESET_CTL_RESET, 1);
	set_switch(c, BCMA_IOCTL, flags, 10);
}

int bcma_core_enable(struct bcma_device *c, u32 flags)
{
	bcma_core_disable(c, flags);
	set_switch(c, BCMA_IOCTL, BCMA_IOCTL_CLK | BCMA_IOCTL_FGC | flags, 0);
	set_switch(c, BCMA_RESET_CTL, 0, 1);
	set_switch(c, BCMA_IOCTL, BCMA_IOCTL_CLK | flags, 1);
	return 0;
}

void bcma_core_set_clockmode(struct bcma_device *c, enum bcma_clkmode mode)
{
	u32 i;

	if (mode != BCMA_CLKMODE_FAST) {
		bcma_mask32(c, BCMA_CLKCTLST, ~BCMA_CLKCTLST_FORCEHT);
		return;
	}
	bcma_set32(c, BCMA_CLKCTLST, BCMA_CLKCTLST_FORCEHT);
	wabn_delay(64);
	for (i = 0; i < 1500 && !(bcma_read32(c, BCMA_CLKCTLST) & BCMA_CLKCTLST_HAVEHT); i++)
		wabn_delay(10);
	if (i == 1500)
		pr_err("the fast clock does not start");
}

/* ------------------------------------------------- the common block and clocks */

static void indirect(struct bcma_drv_cc *cc, u32 at, u32 n, u32 data, u32 mask, u32 set)
{
	bcma_pmu_write32(cc, at, n);
	bcma_pmu_read32(cc, at);
	bcma_pmu_write32(cc, data, mask ? (bcma_pmu_read32(cc, data) & mask) | set : set);
}

void bcma_chipco_pll_write(struct bcma_drv_cc *cc, u32 n, u32 v)
{
	indirect(cc, BCMA_CC_PMU_PLLCTL_ADDR, n, BCMA_CC_PMU_PLLCTL_DATA, 0, v);
}
void bcma_chipco_pll_maskset(struct bcma_drv_cc *cc, u32 n, u32 mask, u32 set)
{
	indirect(cc, BCMA_CC_PMU_PLLCTL_ADDR, n, BCMA_CC_PMU_PLLCTL_DATA, mask, set);
}
void bcma_chipco_chipctl_maskset(struct bcma_drv_cc *cc, u32 n, u32 mask, u32 set)
{
	indirect(cc, BCMA_CC_PMU_CHIPCTL_ADDR, n, BCMA_CC_PMU_CHIPCTL_DATA, mask, set);
}
void bcma_chipco_regctl_maskset(struct bcma_drv_cc *cc, u32 n, u32 mask, u32 set)
{
	indirect(cc, BCMA_CC_PMU_REGCTL_ADDR, n, BCMA_CC_PMU_REGCTL_DATA, mask, set);
}

static u32 pins(struct bcma_drv_cc *cc, u16 at, u32 mask, u32 v)
{
	v = (bcma_cc_read32(cc, at) & ~mask) | (v & mask);
	bcma_cc_write32(cc, at, v);
	return v;
}
u32 bcma_chipco_gpio_out(struct bcma_drv_cc *cc, u32 mask, u32 v) { return pins(cc, BCMA_CC_GPIOOUT, mask, v); }
u32 bcma_chipco_gpio_outen(struct bcma_drv_cc *cc, u32 mask, u32 v) { return pins(cc, BCMA_CC_GPIOOUTEN, mask, v); }
u32 bcma_chipco_gpio_control(struct bcma_drv_cc *cc, u32 mask, u32 v) { return pins(cc, BCMA_CC_GPIOCTL, mask, v); }

/* the crystal of all chips this engine drives */
u32 bcma_chipco_get_alp_clock(struct bcma_drv_cc *cc) { (void)cc; return 20000000; }

/* another frequency for the radio's clock when its harmonics would fall on the channel */
void bcma_pmu_spuravoid_pllupdate(struct bcma_drv_cc *cc, int avoid)
{
	static const u32 value[2][6] = {
		{ 0x11100010, 0x000C0C06, 0x03000A08, 0, 0x200005C0, 0x88888815 },
		{ 0x11500010, 0x000C0C06, 0x0F600A08, 0, 0x2001E920, 0x88888815 } };
	u32 i;

	if (cc->core->bus->chipinfo.id != BCMA_CHIP_ID_BCM43224 && cc->core->bus->chipinfo.id != BCMA_CHIP_ID_BCM43225 &&
	    cc->core->bus->chipinfo.id != BCMA_CHIP_ID_BCM43421)
		return;
	for (i = 0; i < 6; i++) {
		bcma_pmu_write32(cc, BCMA_CC_PMU_PLLCTL_ADDR, i);
		bcma_pmu_write32(cc, BCMA_CC_PMU_PLLCTL_DATA, value[avoid == 1][i]);
	}
	bcma_pmu_set32(cc, BCMA_CC_PMU_CTL, BCMA_CC_PMU_CTL_PLL_UPD);
}

static void start_common(struct bcma_drv_cc *cc)
{
	struct bcma_bus *bus = cc->core->bus;
	u32 on = bus->sprom.leddc_on_time, off = bus->sprom.leddc_off_time;

	if (cc->core->id.rev >= 20) {
		bcma_cc_write32(cc, BCMA_CC_GPIOPULLUP, 0);
		bcma_cc_write32(cc, BCMA_CC_GPIOPULLDOWN, 0);
	}
	if (cc->capabilities & BCMA_CC_CAP_PMU) {
		if (cc->pmu.rev == 1)
			bcma_pmu_mask32(cc, BCMA_CC_PMU_CTL, ~BCMA_CC_PMU_CTL_NOILPONW);
		else
			bcma_pmu_set32(cc, BCMA_CC_PMU_CTL, BCMA_CC_PMU_CTL_NOILPONW);
		if (bus->chipinfo.id == BCMA_CHIP_ID_BCM4313) {
			bcma_pmu_write32(cc, BCMA_CC_PMU_MINRES_MSK, 0x200D);
			bcma_pmu_write32(cc, BCMA_CC_PMU_MAXRES_MSK, 0xFFFF);
		}
		wabn_delay(2000);
		/* the current for the light */
		if (bus->chipinfo.id == BCMA_CHIP_ID_BCM4313) {
			bcma_chipco_chipctl_maskset(cc, 0, ~BCMA_CCTRL_4313_12MA_LED_DRIVE, BCMA_CCTRL_4313_12MA_LED_DRIVE);
		} else if (bus->chipinfo.id == BCMA_CHIP_ID_BCM43224 || bus->chipinfo.id == BCMA_CHIP_ID_BCM43421) {
			u32 bit = bus->chipinfo.rev ? BCMA_CCTRL_43224B0_12MA_LED_DRIVE : BCMA_CCTRL_43224A0_12MA_LED_DRIVE;

			if (!bus->chipinfo.rev)
				bcma_cc_set32(cc, BCMA_CC_CHIPCTL, BCMA_CCTRL_43224_GPIO_TOGGLE);
			bcma_chipco_chipctl_maskset(cc, 0, ~bit, bit);
		}
	}
	if (cc->core->id.rev >= 16) {
		if (!on || !off)
			on = 10, off = 90;
		bcma_cc_write32(cc, BCMA_CC_GPIOTIMER, on << BCMA_CC_GPIOTIMER_ONTIME_SHIFT |
				off << BCMA_CC_GPIOTIMER_OFFTIME_SHIFT);
	}
}

/* -------------------------------------------------------------- PCI Express */

static u32 link_read(struct bcma_drv_pci *pc, u32 at)
{
	pcicore_write32(pc, BCMA_CORE_PCI_PCIEIND_ADDR, at);
	pcicore_read32(pc, BCMA_CORE_PCI_PCIEIND_ADDR);
	return pcicore_read32(pc, BCMA_CORE_PCI_PCIEIND_DATA);
}

static void link_write(struct bcma_drv_pci *pc, u32 at, u32 v)
{
	pcicore_write32(pc, BCMA_CORE_PCI_PCIEIND_ADDR, at);
	pcicore_read32(pc, BCMA_CORE_PCI_PCIEIND_ADDR);
	pcicore_write32(pc, BCMA_CORE_PCI_PCIEIND_DATA, v);
}

static bool serial(struct bcma_drv_pci *pc, u32 word)
{
	u32 i;

	pcicore_write32(pc, BCMA_CORE_PCI_MDIO_DATA, word);
	wabn_delay(10);
	for (i = 0; i < 200; i++) {
		if (pcicore_read32(pc, BCMA_CORE_PCI_MDIO_CONTROL) & BCMA_CORE_PCI_MDIOCTL_ACCESS_DONE)
			return true;
		wabn_sleep(1);
	}
	return false;
}

/* one register of the part that drives the lines; value < 0: read it */
static u16 lines(struct bcma_drv_pci *pc, u16 device, u8 at, s32 value)
{
	u32 word = BCMA_CORE_PCI_MDIODATA_START | BCMA_CORE_PCI_MDIODATA_TA;
	u16 result = 0;

	pcicore_write32(pc, BCMA_CORE_PCI_MDIO_CONTROL,
			BCMA_CORE_PCI_MDIOCTL_PREAM_EN | BCMA_CORE_PCI_MDIOCTL_DIVISOR_VAL);
	if (pc->core->id.rev >= 10) {
		serial(pc, word | BCMA_CORE_PCI_MDIODATA_WRITE | (u32)device << 4 |
		       BCMA_CORE_PCI_MDIODATA_DEV_ADDR << BCMA_CORE_PCI_MDIODATA_DEVADDR_SHF |
		       BCMA_CORE_PCI_MDIODATA_BLK_ADDR << BCMA_CORE_PCI_MDIODATA_REGADDR_SHF);
		word |= BCMA_CORE_PCI_MDIODATA_DEV_ADDR << BCMA_CORE_PCI_MDIODATA_DEVADDR_SHF |
			(u32)at << BCMA_CORE_PCI_MDIODATA_REGADDR_SHF;
	} else {
		word |= (u32)device << BCMA_CORE_PCI_MDIODATA_DEVADDR_SHF_OLD |
			(u32)at << BCMA_CORE_PCI_MDIODATA_REGADDR_SHF_OLD;
	}
	if (value < 0) {
		if (serial(pc, word | BCMA_CORE_PCI_MDIODATA_READ)) {
			wabn_delay(10);
			result = (u16)pcicore_read32(pc, BCMA_CORE_PCI_MDIO_DATA);
		}
	} else {
		serial(pc, word | BCMA_CORE_PCI_MDIODATA_WRITE | (u16)value);
	}
	pcicore_write32(pc, BCMA_CORE_PCI_MDIO_CONTROL, 0);
	return result;
}

/* the copy of the card's stored words in this block has to name the block's own number */
static void own_number(struct bcma_drv_pci *pc)
{
	u16 at = BCMA_CORE_PCI_SPROM(BCMA_CORE_PCI_SPROM_PI_OFFSET), v = pcicore_read16(pc, at);

	if ((v & BCMA_CORE_PCI_SPROM_PI_MASK) >> BCMA_CORE_PCI_SPROM_PI_SHIFT != pc->core->core_index)
		pcicore_write16(pc, at, (u16)(pc->core->core_index << BCMA_CORE_PCI_SPROM_PI_SHIFT |
					      (v & ~BCMA_CORE_PCI_SPROM_PI_MASK)));
}

static void start_link(struct bcma_drv_pci *pc)
{
	bool turned = link_read(pc, BCMA_CORE_PCI_PLP_STATUSREG) & BCMA_CORE_PCI_PLP_POLARITYINV_STAT;
	u16 at = BCMA_CORE_PCI_SPROM(BCMA_CORE_PCI_SPROM_MISC_CONFIG), v;

	lines(pc, BCMA_CORE_PCI_MDIODATA_DEV_RX, BCMA_CORE_PCI_SERDES_RX_CTRL,
	      BCMA_CORE_PCI_SERDES_RX_CTRL_FORCE | (turned ? BCMA_CORE_PCI_SERDES_RX_CTRL_POLARITY : 0));
	v = lines(pc, BCMA_CORE_PCI_MDIODATA_DEV_PLL, BCMA_CORE_PCI_SERDES_PLL_CTRL, -1);
	if (v & BCMA_CORE_PCI_PLL_CTRL_FREQDET_EN)
		lines(pc, BCMA_CORE_PCI_MDIODATA_DEV_PLL, BCMA_CORE_PCI_SERDES_PLL_CTRL,
		      v & ~BCMA_CORE_PCI_PLL_CTRL_FREQDET_EN);
	v = pcicore_read16(pc, at);		/* it wakes up without a reset */
	if (!(v & BCMA_CORE_PCI_SPROM_L23READY_EXIT_NOPERST))
		pcicore_write16(pc, at, v | BCMA_CORE_PCI_SPROM_L23READY_EXIT_NOPERST);
}

void bcma_core_pci_power_save(struct bcma_bus *bus, bool up)
{
	struct bcma_drv_pci *pc = &bus->drv_pci[0];
	u8 rev = pc->core->id.rev;

	if (rev < 15 || rev > 22)
		return;
	lines(pc, BCMA_CORE_PCI_MDIO_BLK1, BCMA_CORE_PCI_MDIO_BLK1_MGMT1, rev <= 20 ? 0x7F64 : 0x7E65);
	lines(pc, BCMA_CORE_PCI_MDIO_BLK1, BCMA_CORE_PCI_MDIO_BLK1_MGMT1, -1);
	lines(pc, BCMA_CORE_PCI_MDIO_BLK1, BCMA_CORE_PCI_MDIO_BLK1_MGMT3, (rev <= 20 ? 0x74 : 0x75) | (up ? 0 : 8));
	lines(pc, BCMA_CORE_PCI_MDIO_BLK1, BCMA_CORE_PCI_MDIO_BLK1_MGMT3, -1);
}

/* the link rests later while the card is on */
static void rest_later(struct bcma_bus *bus, bool later)
{
	struct bcma_drv_pci *pc = &bus->drv_pci[0];
	u32 v = link_read(pc, BCMA_CORE_PCI_DLLP_PMTHRESHREG);

	v = later ? v | BCMA_CORE_PCI_ASPMTIMER_EXTEND : v & ~BCMA_CORE_PCI_ASPMTIMER_EXTEND;
	link_write(pc, BCMA_CORE_PCI_DLLP_PMTHRESHREG, v);
	link_read(pc, BCMA_CORE_PCI_DLLP_PMTHRESHREG);
}
void bcma_host_pci_up(struct bcma_bus *bus) { rest_later(bus, true); }
void bcma_host_pci_down(struct bcma_bus *bus) { rest_later(bus, false); }

/* whether the interrupts of a block reach the machine */
int bcma_host_pci_irq_ctl(struct bcma_bus *bus, struct bcma_device *c, bool enable)
{
	u32 v = osl_pci_read_config(bus->host, BCMA_PCI_IRQMASK, 4), bit = 1u << (8 + c->core_index);

	osl_pci_write_config(bus->host, BCMA_PCI_IRQMASK, 4, enable ? v | bit : v & ~bit);
	return 0;
}

/* ------------------------------------------------------- the card's own values */

enum { WORDS = SSB_SPROMSIZE_WORDS_R4 };

static u8 checksum(const u16 *w)
{
	u32 i, k;
	u8 c = 0xFF;

	for (i = 0; i < 2 * WORDS - 1; i++) {	/* all but the sum itself */
		c ^= (u8)(w[i / 2] >> (i % 2 * 8));
		for (k = 0; k < 8; k++)
			c = (u8)(c >> 1 ^ (c & 1 ? 0xAB : 0));
	}
	return c ^ 0xFF;
}

/* where they are: in a memory beside the chip, or burnt into it; 0: nowhere */
static u16 values_at(struct bcma_bus *bus)
{
	struct bcma_drv_cc *cc = &bus->drv_cc;
	bool beside = true, inside = true;

	if (cc->core->id.rev >= 31)
		beside = (cc->capabilities & BCMA_CC_CAP_SPROM) &&
			 (bcma_cc_read32(cc, BCMA_CC_SROM_CONTROL) & BCMA_CC_SROM_CONTROL_PRESENT);
	else if (bus->chipinfo.id == BCMA_CHIP_ID_BCM4313)
		beside = cc->status & BCMA_CC_CHIPST_4313_SPROM_PRESENT;
	if (beside)
		return BCMA_CC_SPROM;
	if (bus->chipinfo.id == BCMA_CHIP_ID_BCM4313)
		inside = cc->status & BCMA_CC_CHIPST_4313_OTP_PRESENT;
	if (!inside || !(cc->capabilities & BCMA_CC_CAP_OTPS) ||
	    !(bcma_cc_read32(cc, BCMA_CC_OTPS) & BCMA_CC_OTPS_GU_PROG_HW))
		return 0;
	return (u16)(BCMA_CC_SPROM + ((bcma_cc_read32(cc, BCMA_CC_OTPL) & BCMA_CC_OTPL_GURGN_OFFSET) >> 3));
}

#define W(offset) w[(offset) / 2]
#define PART(offset, mask) ((W(offset) & (mask)) >> __builtin_ctz(mask))

static void band_values(u8 *to, u16 v)		/* tssipos, extpa_gain, pdet_range, tr_iso, antswlut */
{
	static const u16 mask[5] = { SSB_SROM8_FEM_TSSIPOS, SSB_SROM8_FEM_EXTPA_GAIN, SSB_SROM8_FEM_PDET_RANGE,
				     SSB_SROM8_FEM_TR_ISO, SSB_SROM8_FEM_ANTSWLUT };
	u32 i;

	for (i = 0; i < 5; i++)
		to[i] = (u8)((v & mask[i]) >> __builtin_ctz(mask[i]));
}

static s8 gain(u16 v)		/* quarter dB; not set: 2 dB */
{
	v &= 0xFF;
	return v == 0xFF ? 8 : (s8)(v >> 6 | (v & 0x3F) << 2);
}

static int read_values(struct bcma_bus *bus)
{
	static const u16 chain[4] = { SSB_SROM8_PWR_INFO_CORE0, SSB_SROM8_PWR_INFO_CORE1, SSB_SROM8_PWR_INFO_CORE2,
				      SSB_SROM8_PWR_INFO_CORE3 };
	struct ssb_sprom *s = &bus->sprom;
	u16 w[WORDS], at = values_at(bus);
	u32 i, k, o;

	if (!at)
		return -ENOENT;
	for (i = 0; i < WORDS; i++)
		w[i] = bcma_read16(bus->drv_cc.core, (u16)(at + 2 * i));
	s->revision = (u8)w[WORDS - 1];
	if (checksum(w) != w[WORDS - 1] >> 8 || s->revision < 8 || s->revision > 11) {
		pr_err("the values stored in the card are damaged or of an unknown kind (%u)", s->revision);
		return -EIO;
	}
	for (i = 0; i < 6; i++)
		s->il0mac[i] = (u8)(W(SSB_SPROM8_IL0MAC + (i & ~1u)) >> (i & 1 ? 0 : 8));
	s->board_rev = W(SSB_SPROM8_BOARDREV);
	s->board_type = W(SSB_SPROM1_SPID);
	s->boardflags_lo = W(SSB_SPROM8_BFLLO), s->boardflags_hi = W(SSB_SPROM8_BFLHI);
	s->boardflags2_lo = W(SSB_SPROM8_BFL2LO), s->boardflags2_hi = W(SSB_SPROM8_BFL2HI);
	s->alpha2[0] = (char)(W(SSB_SPROM8_CCODE) >> 8), s->alpha2[1] = (char)W(SSB_SPROM8_CCODE);
	for (i = 0; i < 4; i++) {		/* the amplifier of each antenna */
		struct ssb_sprom_core_pwr_info *p = &s->core_pwr_info[i];

		o = chain[i];
		p->itssi_2g = PART(o + SSB_SROM8_2G_MAXP_ITSSI, SSB_SPROM8_2G_ITSSI);
		p->maxpwr_2g = PART(o + SSB_SROM8_2G_MAXP_ITSSI, SSB_SPROM8_2G_MAXP);
		p->itssi_5g = PART(o + SSB_SROM8_5G_MAXP_ITSSI, SSB_SPROM8_5G_ITSSI);
		p->maxpwr_5g = PART(o + SSB_SROM8_5G_MAXP_ITSSI, SSB_SPROM8_5G_MAXP);
		p->maxpwr_5gh = PART(o + SSB_SPROM8_5GHL_MAXP, SSB_SPROM8_5GH_MAXP);
		p->maxpwr_5gl = PART(o + SSB_SPROM8_5GHL_MAXP, SSB_SPROM8_5GL_MAXP);
		for (k = 0; k < 3; k++) {
			p->pa_2g[k] = W(o + SSB_SROM8_2G_PA_0 + 2 * k);
			p->pa_5gl[k] = W(o + SSB_SROM8_5GL_PA_0 + 2 * k);
			p->pa_5g[k] = W(o + SSB_SROM8_5G_PA_0 + 2 * k);
			p->pa_5gh[k] = W(o + SSB_SROM8_5GH_PA_0 + 2 * k);
		}
	}
	band_values(&s->fem.ghz2.tssipos, W(SSB_SPROM8_FEM2G));
	band_values(&s->fem.ghz5.tssipos, W(SSB_SPROM8_FEM5G));
	s->ant_available_a = PART(SSB_SPROM8_ANTAVAIL, SSB_SPROM8_ANTAVAIL_A);
	s->ant_available_bg = PART(SSB_SPROM8_ANTAVAIL, SSB_SPROM8_ANTAVAIL_BG);
	s->antenna_gain.a0 = gain(PART(SSB_SPROM8_AGAIN01, SSB_SPROM8_AGAIN0));
	s->antenna_gain.a1 = gain(PART(SSB_SPROM8_AGAIN01, SSB_SPROM8_AGAIN1));
	s->antenna_gain.a2 = gain(PART(SSB_SPROM8_AGAIN23, SSB_SPROM8_AGAIN2));
	s->antenna_gain.a3 = gain(PART(SSB_SPROM8_AGAIN23, SSB_SPROM8_AGAIN3));
	s->txchain = PART(SSB_SPROM8_TXRXC, SSB_SPROM8_TXRXC_TXCHAIN);
	s->rxchain = PART(SSB_SPROM8_TXRXC, SSB_SPROM8_TXRXC_RXCHAIN);
	s->antswitch = PART(SSB_SPROM8_TXRXC, SSB_SPROM8_TXRXC_SWITCH);
	s->leddc_on_time = PART(SSB_SPROM8_LEDDC, SSB_SPROM8_LEDDC_ON);
	s->leddc_off_time = PART(SSB_SPROM8_LEDDC, SSB_SPROM8_LEDDC_OFF);
	s->rxpo2g = PART(SSB_SPROM8_RXPO, SSB_SPROM8_RXPO2G);
	s->rssismf2g = PART(SSB_SPROM8_RSSIPARM2G, SSB_SPROM8_RSSISMF2G);
	s->rssismc2g = PART(SSB_SPROM8_RSSIPARM2G, SSB_SPROM8_RSSISMC2G);
	s->rssisav2g = PART(SSB_SPROM8_RSSIPARM2G, SSB_SPROM8_RSSISAV2G);
	s->pa0b0 = W(SSB_SPROM8_PA0B0), s->pa0b1 = W(SSB_SPROM8_PA0B1), s->pa0b2 = W(SSB_SPROM8_PA0B2);
	/* how much less power for which speed */
	s->cck2gpo = W(SSB_SPROM8_CCK2GPO);
#define TWO(o) (W(o) | (u32)W((o) + 2) << 16)
	s->ofdm2gpo = TWO(SSB_SPROM8_OFDM2GPO), s->ofdm5glpo = TWO(SSB_SPROM8_OFDM5GLPO);
	s->ofdm5gpo = TWO(SSB_SPROM8_OFDM5GPO), s->ofdm5ghpo = TWO(SSB_SPROM8_OFDM5GHPO);
	for (i = 0; i < 8; i++) {
		s->mcs2gpo[i] = W(SSB_SPROM8_2G_MCSPO + 2 * i);
		s->mcs5gpo[i] = W(SSB_SPROM8_5G_MCSPO + 2 * i);
		s->mcs5glpo[i] = W(SSB_SPROM8_5GL_MCSPO + 2 * i);
		s->mcs5ghpo[i] = W(SSB_SPROM8_5GH_MCSPO + 2 * i);
	}
	s->cddpo = W(SSB_SPROM8_CDDPO), s->stbcpo = W(SSB_SPROM8_STBCPO);
	s->bw40po = W(SSB_SPROM8_BW40PO), s->bwduppo = W(SSB_SPROM8_BWDUPPO);
	/* temperature */
	s->rawtempsense = PART(SSB_SPROM8_RAWTS, SSB_SPROM8_RAWTS_RAWTEMP);
	s->measpower = PART(SSB_SPROM8_RAWTS, SSB_SPROM8_RAWTS_MEASPOWER);
	s->tempsense_slope = PART(SSB_SPROM8_OPT_CORRX, SSB_SPROM8_OPT_CORRX_TEMP_SLOPE);
	s->tempcorrx = PART(SSB_SPROM8_OPT_CORRX, SSB_SPROM8_OPT_CORRX_TEMPCORRX);
	s->tempsense_option = PART(SSB_SPROM8_OPT_CORRX, SSB_SPROM8_OPT_CORRX_TEMP_OPTION);
	s->freqoffset_corr = PART(SSB_SPROM8_HWIQ_IQSWP, SSB_SPROM8_HWIQ_IQSWP_FREQ_CORR);
	s->iqcal_swp_dis = PART(SSB_SPROM8_HWIQ_IQSWP, SSB_SPROM8_HWIQ_IQSWP_IQCAL_SWP);
	s->hw_iqcal_en = PART(SSB_SPROM8_HWIQ_IQSWP, SSB_SPROM8_HWIQ_IQSWP_HW_IQCAL);
	s->tempthresh = PART(SSB_SPROM8_THERMAL, SSB_SPROM8_THERMAL_TRESH);
	s->tempoffset = PART(SSB_SPROM8_THERMAL, SSB_SPROM8_THERMAL_OFFSET);
	s->phycal_tempdelta = PART(SSB_SPROM8_TEMPDELTA, SSB_SPROM8_TEMPDELTA_PHYCAL);
	return 0;
}

/* --------------------------------------------------------------------- start */

int wabn_bus_attach(struct bcma_bus *bus)
{
	struct bcma_drv_cc *cc = &bus->drv_cc;
	int error = find_blocks(bus);

	bus->mapped_core = NULL;
	if (error) {
		pr_err("the list of the chip's blocks cannot be read (%d)", error);
		return error;
	}
	cc->core = bcma_find_core(bus, BCMA_CORE_CHIPCOMMON);
	bus->drv_pci[0].core = bcma_find_core(bus, BCMA_CORE_PCIE);
	if (!cc->core || !bus->drv_pci[0].core || !bcma_find_core(bus, BCMA_CORE_80211)) {
		pr_err("a block is missing in chip %u", bus->chipinfo.id);
		return -ENODEV;
	}
	pr_info("chip %u revision %u, Wi-Fi block revision %u, PCI Express block revision %u", bus->chipinfo.id,
		bus->chipinfo.rev, bcma_find_core(bus, BCMA_CORE_80211)->id.rev, bus->drv_pci[0].core->id.rev);
	cc->status = bcma_cc_read32(cc, BCMA_CC_CHIPSTAT);
	cc->capabilities = bcma_cc_read32(cc, BCMA_CC_CAP);
	cc->pmu.core = cc->core;
	if (cc->capabilities & BCMA_CC_CAP_PMU)
		cc->pmu.rev = bcma_pmu_read32(cc, BCMA_CC_PMU_CAP) & BCMA_CC_PMU_CAP_REVISION;
	own_number(&bus->drv_pci[0]);
	error = read_values(bus);
	if (error)
		return error;
	start_common(cc);
	start_link(&bus->drv_pci[0]);
	return 0;
}
