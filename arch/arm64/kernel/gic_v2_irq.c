/*
 * Minimal GICv2 support for generic (non-Apple) ARMv8 boards.
 *
 * Open-source XNU has no interrupt controller driver: on Apple hardware that
 * is a kext (AppleInterruptController), and the timer arrives as FIQ. Here
 * everything is a Group 1 IRQ, which is what an EL1 guest gets from a stock
 * hypervisor or from QEMU's virt machine:
 *
 *   - the CPU interface is driven through GICC_* MMIO registers
 *   - the EL1 virtual timer PPI is routed to the kernel's rtclock
 *   - with more than one processor (psci_smp.c), two software-generated
 *     interrupts carry the kernel's signals between them: cpu_signal() and
 *     the order to stop when the system goes back to the boot loader
 *   - a shared peripheral interrupt (SPI, numbers 32 to 1019) is a driver's once it
 *     is attached (gic_v3_spi_attach()): configured, routed to the processor that
 *     attaches it, enabled, and its handler called in interrupt context for each
 *     one that arrives, before it is ended
 *   - any other interrupt that fires is masked (an LPI cannot be, here) and
 *     counted, until a real driver registers a handler for it
 *
 * Every processor has its own CPU interface, and sets it up for itself
 * (gic_v3_irq_cpu_init(), from PE_init_cpu()).
 *
 * Registers come from the device tree node /arm-io/gic:
 *   reg = <distributor offset, size, CPU-interface offset, size>
 */
#include <mach/mach_types.h>
#include <kern/debug.h>
#include <kern/simple_lock.h>
#include <os/atomic_private.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/machine_cpu.h>
#include <arm/machine_routines.h>
#include <arm/rtclock.h>
#include <arm64/psci_smp.h>
#include <arm64/proc_reg.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <pexpert/arm64/board_config.h>

#if defined(HAKIOS_GIC_V2)

#define GICD_CTLR               0x0000
#define GICD_CTLR_RWP           (1u << 31)
#define GICD_ISENABLER(n)       (0x0100 + 4 * (n))
#define GICD_ICENABLER(n)       (0x0180 + 4 * (n))
#define GICD_ICPENDR(n)         (0x0280 + 4 * (n))
#define GICD_ICACTIVER(n)       (0x0380 + 4 * (n))
#define GICD_IPRIORITYR(n)      (0x0400 + (n))
#define GICD_ICFGR(n)           (0x0c00 + 4 * (n))
#define GICD_IGRPMODR(n)        (0x0d00 + 4 * (n))
#define GICD_ITARGETSR(n)       (0x0800 + (n))
#define GICD_SGIR               0x0f00
#define GICD_TYPER              0x0004
#define GICD_SIZE_LEAST         0x10000

/* GICC CPU interface registers */
#define GICC_CTLR               0x0000
#define GICC_PMR                0x0004
#define GICC_BPR                0x0008
#define GICC_IAR                0x000c
#define GICC_EOIR               0x0010
#define GICC_DIR                0x0014
#define GICC_SIZE               0x2000

/* GICv2 SGIs/PPIs use banked distributor registers (offset 0-31) */
#define GICD_ISENABLER0         GICD_ISENABLER(0)
#define GICD_ICENABLER0         GICD_ICENABLER(0)
#define GICD_ICPENDR0           GICD_ICPENDR(0)
#define GICD_ICACTIVER0         GICD_ICACTIVER(0)
#define GICD_ICFGR0             GICD_ICFGR(0)

#define GIC_SGI_SIGNAL          0
#define GIC_SGI_STOP            1
#define GIC_INTID_VTIMER        27
#define GIC_INTID_VTIMER_QCOM   20      /* where Qualcomm's older SoCs have it (MSM8976: PPI 4); nothing else's elsewhere */
#define GIC_INTID_SPI_MIN       32
#define GIC_INTID_SPURIOUS_MIN  1020
#define GIC_INTID_SPURIOUS_MOST 1023
#define GIC_SPI_MOST            48
#define GIC_PRIORITY_DEFAULT    0xa0

static vm_offset_t gicd_base, gicc_base;
static uint32_t gic_intid_most = 1019;
/*
 * A GICv2 knows a processor by the number of its CPU interface, 0 to 7, not by its affinity: the bit each processor reads
 * in its own banked GICD_ITARGETSR0. By cluster and core (gic_slot()): the two clusters of a big.LITTLE share Aff0.
 */
static uint8_t gic_cpu_mask[8];
static bool gic_cpu_up[MAX_CPUS];

#define GIC_IAR_TAKEN           (1ULL << 63)
static uint64_t gic_active_iar[MAX_CPUS];
uint64_t        gic_unhandled_count;
uint32_t        gic_last_unhandled;

struct gic_spi {
	uint32_t intid;
	void   (*handler)(void *context, uint32_t intid);
	void    *context;
	uint32_t busy;
	uint64_t count;
};
static struct gic_spi gic_spi[GIC_SPI_MOST];
static decl_simple_lock_data(, gic_spi_lock);

void gic_v3_irq_cpu_init(void);
void gic_v3_irq_quiesce(void);
kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context);
void gic_v3_spi_mask(uint32_t intid);
void gic_v3_spi_unmask(uint32_t intid);
void gic_v3_spi_detach(uint32_t intid);
uint64_t gic_v3_spi_count(uint32_t intid);
void gic_v3_irq_cpu_shutdown(void);
void gic_v3_irq_sleep_enter(void);
void gic_v3_irq_sleep_exit(void);
void gic_v3_irq_signal(uint32_t phys_id);
void gic_v3_irq_signal_stop(uint32_t phys_id);

static inline uint32_t
gic_read32(vm_offset_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline void
gic_write32(vm_offset_t addr, uint32_t value)
{
	*(volatile uint32_t *)addr = value;
}

/*
 * GICv2: mask via distributor banked registers for PPIs (intid < 32),
 * or standard distributor registers for SPIs (intid >= 32).
 */
static void
gic_mask(uint32_t intid)
{
	if (intid < 32) {
		gic_write32(gicd_base + GICD_ICENABLER0, 1u << intid);
	} else if (intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
	}
}

static inline uint32_t
gic_slot(uint64_t mpidr)
{
	return (uint32_t)((mpidr >> 8 & 1) * 4 + (mpidr & 3));
}

/* GICv2: send SGI via GICD_SGIR register */
static void
gic_send_sgi(uint32_t phys_id, uint32_t sgi)
{
	uint32_t mask = gic_cpu_mask[gic_slot(phys_id)];

	if (mask == 0) {
		mask = 1u << gic_slot(phys_id);         /* (not up yet: the usual numbering) */
	}
	__builtin_arm_dsb(DSB_ISHST);           /* what the other processor is to see, before the interrupt */
	gic_write32(gicd_base + GICD_SGIR, mask << 16 | sgi);
}

void
gic_v3_irq_signal(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_SIGNAL);
}

void
gic_v3_irq_signal_stop(uint32_t phys_id)
{
	gic_send_sgi(phys_id, GIC_SGI_STOP);
}

static bool
gic_spi_handle(uint32_t intid)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		struct gic_spi *spi = &gic_spi[i];

		if (os_atomic_load(&spi->intid, acquire) == intid) {
			os_atomic_inc(&spi->busy, seq_cst);
			if (os_atomic_load(&spi->intid, seq_cst) == intid) {
				spi->count++;
				spi->handler(spi->context, intid);
			}
			os_atomic_dec(&spi->busy, release);
			return true;
		}
	}
	return false;
}

static void
gic_distributor_settle(void)
{
	while (gic_read32(gicd_base + GICD_CTLR) & GICD_CTLR_RWP) {
		/* wait */
	}
}

void
gic_v3_spi_mask(uint32_t intid)
{
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
		gic_distributor_settle();
	}
}

void
gic_v3_spi_unmask(uint32_t intid)
{
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ISENABLER(intid / 32), 1u << (intid % 32));
	}
}

kern_return_t
gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid), void *context)
{
	struct gic_spi *slot = NULL;
	uint32_t config;

	if (gicd_base == 0 || intid < GIC_INTID_SPI_MIN || intid >= GIC_INTID_SPURIOUS_MIN || intid > gic_intid_most ||
	    handler == NULL) {
		return KERN_INVALID_ARGUMENT;
	}
	simple_lock(&gic_spi_lock, LCK_GRP_NULL);
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			simple_unlock(&gic_spi_lock);
			return KERN_NAME_EXISTS;
		}
		if (slot == NULL && gic_spi[i].intid == 0 && gic_spi[i].busy == 0) {
			slot = &gic_spi[i];
		}
	}
	if (slot == NULL) {
		simple_unlock(&gic_spi_lock);
		return KERN_RESOURCE_SHORTAGE;
	}
	slot->handler = handler;
	slot->context = context;
	slot->count = 0;
	os_atomic_store(&slot->intid, intid, release);

	gic_v3_spi_mask(intid);
	gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
	gic_write32(gicd_base + GICD_ICACTIVER(intid / 32), 1u << (intid % 32));
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(intid)) = GIC_PRIORITY_DEFAULT;
	config = gic_read32(gicd_base + GICD_ICFGR(intid / 16)) & ~(3u << (intid % 16 * 2));
	gic_write32(gicd_base + GICD_ICFGR(intid / 16), config | (edge ? 2u : 0u) << (intid % 16 * 2));
	/* Route to this CPU: write its mask byte to GICD_ITARGETSR */
	*(volatile uint8_t *)(gicd_base + GICD_ITARGETSR(intid)) = gic_cpu_mask[gic_slot(__builtin_arm_rsr64("MPIDR_EL1"))];
	simple_unlock(&gic_spi_lock);
	gic_distributor_settle();
	gic_v3_spi_unmask(intid);
	return KERN_SUCCESS;
}

void
gic_v3_spi_detach(uint32_t intid)
{
	gic_v3_spi_mask(intid);
	if (gicd_base != 0 && intid >= GIC_INTID_SPI_MIN && intid < GIC_INTID_SPURIOUS_MIN) {
		gic_write32(gicd_base + GICD_ICPENDR(intid / 32), 1u << (intid % 32));
	}
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			os_atomic_store(&gic_spi[i].intid, 0, seq_cst);
			while (os_atomic_load(&gic_spi[i].busy, seq_cst) != 0) {
				/* wait */
			}
		}
	}
}

uint64_t
gic_v3_spi_count(uint32_t intid)
{
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		if (gic_spi[i].intid == intid) {
			return gic_spi[i].count;
		}
	}
	return 0;
}

static void
gic_irq_handler(__unused void *target, __unused void *refCon, __unused void *nub, __unused int source)
{
	int cpu = cpu_number();

	for (;;) {
		uint32_t iar = gic_read32(gicc_base + GICC_IAR);
		uint32_t intid = iar & 0x3ff;

		if (intid >= GIC_INTID_SPURIOUS_MIN && intid <= GIC_INTID_SPURIOUS_MOST) {
			break;
		}
		gic_active_iar[cpu] = iar | GIC_IAR_TAKEN;

		if (intid == GIC_INTID_VTIMER || intid == GIC_INTID_VTIMER_QCOM) {
			getCpuDatap()->cpu_decrementer = -1;
			rtclock_intr(TRUE);
		} else if (intid == GIC_SGI_SIGNAL) {
			cpu_signal_handler();
		} else if (intid == GIC_SGI_STOP) {
			psci_smp_stop_here();
		} else if (intid >= GIC_INTID_SPI_MIN && gic_spi_handle(intid)) {
			/* a driver's */
		} else {
			gic_mask(intid);
			gic_unhandled_count++;
			gic_last_unhandled = intid;
		}

		gic_write32(gicc_base + GICC_EOIR, iar);
		gic_active_iar[cpu] = 0;
	}
}

void
gic_v3_irq_quiesce(void)
{
	int cpu;

	if (gicd_base == 0) {
		return;
	}
	cpu = cpu_number();
	for (unsigned i = 0; i < GIC_SPI_MOST; i++) {
		uint32_t intid = gic_spi[i].intid;

		if (intid != 0) {
			gic_write32(gicd_base + GICD_ICENABLER(intid / 32), 1u << (intid % 32));
		}
	}
	if (gic_active_iar[cpu] != 0) {
		gic_write32(gicc_base + GICC_EOIR, (uint32_t)(gic_active_iar[cpu] & ~GIC_IAR_TAKEN));
		gic_active_iar[cpu] = 0;
	}
}

void
gic_v3_irq_cpu_shutdown(void)
{
	int cpu;

	if (gicd_base == 0) {
		return;
	}
	cpu = cpu_number();
	if (gic_active_iar[cpu] != 0) {
		gic_write32(gicc_base + GICC_EOIR, (uint32_t)(gic_active_iar[cpu] & ~GIC_IAR_TAKEN));
		gic_active_iar[cpu] = 0;
	}
	/* Disable all interrupts on this CPU interface */
	gic_write32(gicc_base + GICC_CTLR, 0);
	gic_write32(gicc_base + GICC_PMR, 0xff);
	gic_cpu_up[cpu_number()] = false;
}

#define GIC_PRIORITY_SLEEP_TIMER        0x00
#define GIC_PRIORITY_SLEEP_MASK         0x40

void
gic_v3_irq_sleep_enter(void)
{
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_SLEEP_TIMER;
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER_QCOM)) = GIC_PRIORITY_SLEEP_TIMER;
	gic_write32(gicc_base + GICC_PMR, GIC_PRIORITY_SLEEP_MASK);
}

void
gic_v3_irq_sleep_exit(void)
{
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER_QCOM)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicc_base + GICC_PMR, 0xff);
}

/* Per-CPU bring-up: every processor calls this for itself. */
void
gic_v3_irq_cpu_init(void)
{
	int cpu = cpu_number();

	if (gicd_base == 0) {
		DTEntry entry;
		void const *prop;
		unsigned int prop_size;

		if (SecureDTLookupEntry(NULL, "/arm-io/gic", &entry) != kSuccess ||
		    SecureDTGetProperty(entry, "reg", &prop, &prop_size) != kSuccess ||
		    prop_size < 4 * sizeof(uint64_t)) {
			panic("gic: no usable /arm-io/gic node in the device tree");
		}
		uint64_t const *reg = prop;
		uint64_t soc_base = pe_arm_get_soc_base_phys(), gicd_phys, gicc_phys, end;

		if (reg[1] < GICD_SIZE_LEAST || __builtin_add_overflow(soc_base, reg[0], &gicd_phys) ||
		    __builtin_add_overflow(gicd_phys, reg[1], &end) || __builtin_add_overflow(soc_base, reg[2], &gicc_phys) ||
		    __builtin_add_overflow(gicc_phys, reg[3], &end)) {
			panic("gic: the device tree's /arm-io/gic reg is unusable: distributor 0x%llx size 0x%llx, "
			    "CPU interface 0x%llx size 0x%llx", reg[0], reg[1], reg[2], reg[3]);
		}
		simple_lock_init(&gic_spi_lock, 0);
		gicd_base = ml_io_map(gicd_phys, reg[1]);
		/* GICC: use reg[2] offset, size from reg[3], minimum 0x2000 */
		vm_size_t gicc_sz = reg[3] > 0x2000 ? (vm_size_t)reg[3] : 0x2000;
		gicc_base = ml_io_map(gicc_phys, gicc_sz);
		if (gicd_base == 0 || gicc_base == 0) {
			panic("gic: cannot map the distributor/CPU interface");
		}
		{
			uint32_t typer = gic_read32(gicd_base + GICD_TYPER);
			uint32_t lines = typer & 0x1f, most = 32 * (lines + 1) - 1;

			gic_intid_most = most < GIC_INTID_SPURIOUS_MIN - 1 ? most : GIC_INTID_SPURIOUS_MIN - 1;
		}
		/* both groups: seen from the non-secure side bit 0 is group 1's and the other is not there */
		gic_write32(gicd_base + GICD_CTLR, 3);
		gic_distributor_settle();
	} else if (gic_cpu_up[cpu]) {
		return;
	}

	/*
	 * Read our CPU identity from the distributor's banked ITARGETSR
	 * at offset 0x800 (same byte for intid 0-31).
	 */
	gic_cpu_mask[gic_slot(__builtin_arm_rsr64("MPIDR_EL1"))] = *(volatile uint8_t *)(gicd_base + GICD_ITARGETSR(0));

	/*
	 * SGIs/PPIs via distributor banked registers for this CPU.
	 * Virtual timer PPI (27) + signal SGIs (0, 1) if SMP.
	 */
	uint32_t mine = 1u << GIC_INTID_VTIMER | 1u << GIC_INTID_VTIMER_QCOM;
	if (ml_get_cpu_count() > 1) {
		uint32_t sgis = (1u << GIC_SGI_SIGNAL) | (1u << GIC_SGI_STOP);

		gic_write32(gicd_base + GICD_ICACTIVER0, sgis);
		gic_write32(gicd_base + GICD_ICPENDR0, sgis);
		*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_SGI_SIGNAL)) = GIC_PRIORITY_DEFAULT;
		*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_SGI_STOP)) = GIC_PRIORITY_DEFAULT;
		mine |= sgis;
	}

	/* PPIs: default priority, enabled */
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER)) = GIC_PRIORITY_DEFAULT;
	*(volatile uint8_t *)(gicd_base + GICD_IPRIORITYR(GIC_INTID_VTIMER_QCOM)) = GIC_PRIORITY_DEFAULT;
	gic_write32(gicd_base + GICD_ISENABLER0, mine);

	/* CPU interface: accept all priorities, no preemption, Group 1 on */
	gic_write32(gicc_base + GICC_PMR, 0xf0);
	gic_write32(gicc_base + GICC_BPR, 0);
	gic_write32(gicc_base + GICC_CTLR, 1); /* enable = 1 */
	gic_cpu_up[cpu] = true;

	ml_install_interrupt_handler(NULL, 0, NULL, gic_irq_handler, NULL);
	kprintf("gic: v2, distributor %p, cpu %d's CPU interface %p, virtual timer on PPI %d\n",
	    (void *)gicd_base, cpu, (void *)gicc_base, GIC_INTID_VTIMER);
}

#endif /* HAKIOS_GIC_V2 */
