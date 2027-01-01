/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_bsd.h -- what the OpenBSD iwm driver (os/third_party/openbsd-iwm, unmodified) uses of its kernel, for one thread of the Symbian kernel:
 * mbufs, DMA memory, timeouts, tasks, sleep and wakeup, a network interface that only holds data. Every <sys/...>, <net/...>, <netinet/...> and
 * <machine/...> header the driver includes is a file that includes this one (build_iwm.sh writes them), except the three that are OpenBSD's own.
 * Everything runs in the one thread that calls phe_iwm_*(): an interrupt handler only asks that thread to run. So splnet() and the locks do nothing, and
 * a sleeping driver function (tsleep_nsec) serves the chip's interrupts itself until somebody calls wakeup(). phe_iwm_bsd.c has the functions. */
#ifndef PHE_IWM_BSD_H
#define PHE_IWM_BSD_H

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include "phe_iwm.h"

#define _KERNEL 1
#define IEEE80211_STA_ONLY 1		/* no access point, no ad hoc network */
#define NBPFILTER 0

typedef uint8_t u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int8_t __int8_t;
typedef unsigned char u_char;
typedef unsigned short u_short;
typedef unsigned int u_int;
typedef unsigned long u_long;
typedef char *caddr_t;
typedef long long time_t;
typedef long ssize_t;

#define __packed __attribute__((__packed__))
#define __aligned(x) __attribute__((__aligned__(x)))
#define __unused __attribute__((__unused__))
#define __dead __attribute__((__noreturn__))
#define __inline inline
#define __predict_true(x) __builtin_expect(!!(x), 1)
#define __predict_false(x) __builtin_expect(!!(x), 0)
#define __CTASSERT(x) _Static_assert(x, #x)
#define CTASSERT(x) __CTASSERT(x)

#define NBBY 8
#define PAGE_SIZE 4096
#define nitems(a) (sizeof(a) / sizeof((a)[0]))
#define howmany(x, y) (((x) + ((y) - 1)) / (y))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
static inline u_int min(u_int a, u_int b) { return a < b ? a : b; }
static inline u_int max(u_int a, u_int b) { return a > b ? a : b; }
#define setbit(a, i) ((a)[(i) / NBBY] |= 1 << ((i) % NBBY))
#define clrbit(a, i) ((a)[(i) / NBBY] &= ~(1 << ((i) % NBBY)))
#define isset(a, i) ((a)[(i) / NBBY] & (1 << ((i) % NBBY)))
#define isclr(a, i) (((a)[(i) / NBBY] & (1 << ((i) % NBBY))) == 0)
#define ISSET(t, f) ((t) & (f))

/* x86 and ARM run little-endian here */
#define htole16(x) ((uint16_t)(x))
#define htole32(x) ((uint32_t)(x))
#define htole64(x) ((uint64_t)(x))
#define le16toh(x) ((uint16_t)(x))
#define le32toh(x) ((uint32_t)(x))
#define le64toh(x) ((uint64_t)(x))
#define letoh16(x) le16toh(x)
#define letoh32(x) le32toh(x)
#define letoh64(x) le64toh(x)
#define htobe16(x) __builtin_bswap16(x)
#define htobe32(x) __builtin_bswap32(x)
#define betoh16(x) __builtin_bswap16(x)
#define ntohs(x) __builtin_bswap16(x)
#define htons(x) __builtin_bswap16(x)

#define EPERM 1
#define ENOENT 2
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define ENOMEM 12
#define EBUSY 16
#define ENODEV 19
#define EINVAL 22
#define EFBIG 27
#define ENOSPC 28
#define ERANGE 34
#define EWOULDBLOCK 35
#define ENOBUFS 55
#define ETIMEDOUT 60
#define ENOTTY 25
#define ENOTSUP 91
#define ENETRESET 52

/* --- C library */
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int phe_iwm_printf(const char *, ...) __attribute__((format(printf, 1, 2)));
int phe_iwm_snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
void phe_iwm_panic(const char *, ...) __dead;
#define printf phe_iwm_printf
#define snprintf phe_iwm_snprintf
#define panic phe_iwm_panic
#define KASSERT(e) ((e) ? (void)0 : phe_iwm_panic("assertion \"%s\" failed: line %d", #e, __LINE__))
#define bcopy(s, d, n) memmove(d, s, n)
#define bzero(d, n) memset(d, 0, n)

/* --- memory */
#define M_DEVBUF 2
#define M_TEMP 127
#define M_WAITOK 0x0001
#define M_NOWAIT 0x0002
#define M_CANFAIL 0x0004
#define M_ZERO 0x0008
void *phe_iwm_malloc(size_t, int);
void phe_iwm_free(void *, size_t);
#define malloc(n, type, flags) phe_iwm_malloc(n, flags)
#define free(p, type, n) phe_iwm_free((void *)(p), n)
int loadfirmware(const char *, u_char **, size_t *);

/* --- time */
struct timeval { time_t tv_sec; long tv_usec; };
struct timespec { time_t tv_sec; long tv_nsec; };
void getmicrouptime(struct timeval *);
#define timerclear(t) ((t)->tv_sec = (t)->tv_usec = 0)
#define timerisset(t) ((t)->tv_sec || (t)->tv_usec)
#define timercmp(a, b, op) ((a)->tv_sec == (b)->tv_sec ? (a)->tv_usec op (b)->tv_usec : (a)->tv_sec op (b)->tv_sec)
#define timeradd(a, b, r) do { \
	(r)->tv_sec = (a)->tv_sec + (b)->tv_sec; (r)->tv_usec = (a)->tv_usec + (b)->tv_usec; \
	if ((r)->tv_usec >= 1000000) { (r)->tv_sec++; (r)->tv_usec -= 1000000; } } while (0)
#define timersub(a, b, r) do { \
	(r)->tv_sec = (a)->tv_sec - (b)->tv_sec; (r)->tv_usec = (a)->tv_usec - (b)->tv_usec; \
	if ((r)->tv_usec < 0) { (r)->tv_sec--; (r)->tv_usec += 1000000; } } while (0)
#define USEC_TO_TIMEVAL(us, t) ((t)->tv_sec = (us) / 1000000, (t)->tv_usec = (us) % 1000000)
#define MSEC_TO_NSEC(ms) ((uint64_t)(ms) * 1000000ull)
#define SEC_TO_NSEC(s) ((uint64_t)(s) * 1000000000ull)
#define INFSLP UINT64_MAX
#define DELAY(us) phe_iwm_delay_us(us)

struct timeout {
	void (*to_fn)(void *);
	void *to_arg;
	struct timeout *to_next;
	uint64_t to_due;		/* phe_iwm_time_us() */
	int to_on;
};
void timeout_set(struct timeout *, void (*)(void *), void *);
int timeout_add_usec(struct timeout *, int);
int timeout_add_msec(struct timeout *, int);
int timeout_add_sec(struct timeout *, int);
int timeout_del(struct timeout *);
#define timeout_pending(t) ((t)->to_on)
#define timeout_initialized(t) ((t)->to_fn != NULL)

/* --- tasks: a function that may sleep, run later by the thread */
struct taskq;
struct task {
	void (*t_func)(void *);
	void *t_arg;
	struct task *t_next;
	int t_on;
};
extern struct taskq *const systq;
struct taskq *taskq_create(const char *, unsigned int, int, unsigned int);
void task_set(struct task *, void (*)(void *), void *);
int task_add(struct taskq *, struct task *);
int task_del(struct taskq *, struct task *);
#define task_pending(t) ((t)->t_on)

/* --- sleep, locks: one thread */
#define PCATCH 0x100
#define IPL_NET 0
#define splnet() 0
#define splx(s) ((void)(s))
#define splassert(l) ((void)0)
int tsleep_nsec(const volatile void *, int, const char *, uint64_t);
void wakeup(const volatile void *);

struct refcnt { u_int r_refs; };
#define refcnt_init(r) ((void)((r)->r_refs = 1))
#define refcnt_take(r) ((void)((r)->r_refs++))
#define refcnt_rele(r) (--(r)->r_refs == 0)
#define refcnt_rele_wake(r) do { if (refcnt_rele(r)) wakeup(r); } while (0)
void refcnt_finalize(struct refcnt *, const char *);

struct rwlock { int rwl; };
#define RW_WRITE 1
#define RW_INTR 0x10
#define rw_init(l, n) ((void)((l)->rwl = 0))
#define rw_enter(l, f) 0
#define rw_enter_write(l) ((void)0)
#define rw_exit(l) ((void)0)
#define rw_assert_wrlock(l) ((void)0)

/* --- mbufs: a header and one shared buffer of 4096 bytes that the device can reach */
#define MCLBYTES 2048
#define MHLEN 0
#define MT_DATA 1
#define M_DONTWAIT M_NOWAIT
#define M_WAIT M_WAITOK
#define M_EXT 0x0001
#define M_PKTHDR 0x0002
#define M_PHE_TX 0x8000			/* m_freem() tells phe_iwm_tx_freed(m_pkthdr.ph_cookie) */
#define M_COPYALL 1000000000
struct phe_cluster;
struct mbuf {
	struct mbuf *m_next, *m_nextpkt;
	caddr_t m_data;
	u_int m_len;
	u_int m_flags;
	struct { void *ph_cookie; int len; u_int ph_rtableid; } m_pkthdr;
	struct { caddr_t ext_buf; u_int ext_size; } m_ext;
	struct phe_cluster *m_cl;
};
#define mtod(m, t) ((t)((m)->m_data))
struct mbuf *phe_iwm_mclget(struct mbuf *, u_int);
struct mbuf *m_gethdr(int, int);
#define MCLGET(m, how) ((void)phe_iwm_mclget(m, MCLBYTES))
#define MCLGETL(m, how, n) phe_iwm_mclget(m, n)
struct mbuf *m_freem(struct mbuf *);
void m_adj(struct mbuf *, int);
struct mbuf *m_copym(struct mbuf *, int, int, int);
struct mbuf *m_pullup(struct mbuf *, int);
int m_defrag(struct mbuf *, int);

struct mbuf_list { struct mbuf *ml_head, *ml_tail; u_int ml_len; };
#define MBUF_LIST_INITIALIZER() { NULL, NULL, 0 }
void ml_init(struct mbuf_list *);
void ml_enqueue(struct mbuf_list *, struct mbuf *);
struct mbuf *ml_dequeue(struct mbuf_list *);
u_int ml_purge(struct mbuf_list *);
#define ml_empty(l) ((l)->ml_len == 0)
#define ml_len(l) ((l)->ml_len)
struct mbuf_queue { struct mbuf_list mq_list; };
#define mq_init(q, n, ipl) ml_init(&(q)->mq_list)
#define mq_enqueue(q, m) (ml_enqueue(&(q)->mq_list, m), 0)
#define mq_dequeue(q) ml_dequeue(&(q)->mq_list)
#define mq_purge(q) ml_purge(&(q)->mq_list)
#define mq_empty(q) ml_empty(&(q)->mq_list)

/* --- registers and DMA memory: physically contiguous, the processors' caches are seen by the device */
typedef int bus_space_tag_t;
typedef volatile uint8_t *bus_space_handle_t;
typedef unsigned long bus_size_t;
typedef uint64_t bus_addr_t;
typedef int bus_dma_tag_t;
#define bus_space_read_4(t, h, o) (*(volatile uint32_t *)((h) + (o)))
#ifdef PHE_IWM_REG_HOOK				/* the test's registers are memory: it has to see the writes */
void phe_iwm_test_write(unsigned long, uint32_t);
#define bus_space_write_4(t, h, o, v) phe_iwm_test_write(o, v)
#else
#define bus_space_write_4(t, h, o, v) ((void)(*(volatile uint32_t *)((h) + (o)) = (v)))
#endif
#define bus_space_write_1(t, h, o, v) ((void)(*(h + (o)) = (v)))
#define BUS_SPACE_BARRIER_READ 1
#define BUS_SPACE_BARRIER_WRITE 2
#define bus_space_barrier(t, h, o, l, f) __sync_synchronize()

typedef struct { bus_addr_t ds_addr; bus_size_t ds_len; } bus_dma_segment_t;
struct bus_dmamap { int dm_nsegs, dm_max; bus_size_t dm_mapsize; bus_dma_segment_t dm_segs[1]; };
typedef struct bus_dmamap *bus_dmamap_t;
#define BUS_DMA_NOWAIT 1
#define BUS_DMA_ALLOCNOW 2
#define BUS_DMA_WRITE 4
#define BUS_DMA_READ 8
#define BUS_DMA_ZERO 16
#define BUS_DMASYNC_PREREAD 1
#define BUS_DMASYNC_POSTREAD 2
#define BUS_DMASYNC_PREWRITE 4
#define BUS_DMASYNC_POSTWRITE 8
int bus_dmamap_create(bus_dma_tag_t, bus_size_t, int, bus_size_t, bus_size_t, int, bus_dmamap_t *);
void bus_dmamap_destroy(bus_dma_tag_t, bus_dmamap_t);
int bus_dmamap_load(bus_dma_tag_t, bus_dmamap_t, void *, bus_size_t, void *, int);
int bus_dmamap_load_mbuf(bus_dma_tag_t, bus_dmamap_t, struct mbuf *, int);
void bus_dmamap_unload(bus_dma_tag_t, bus_dmamap_t);
#define bus_dmamap_sync(t, m, o, l, f) __sync_synchronize()
int bus_dmamem_alloc(bus_dma_tag_t, bus_size_t, bus_size_t, bus_size_t, bus_dma_segment_t *, int, int *, int);
int bus_dmamem_map(bus_dma_tag_t, bus_dma_segment_t *, int, size_t, caddr_t *, int);
#define bus_dmamem_unmap(t, v, n) ((void)0)
#define bus_dmamem_free(t, s, n) ((void)0)	/* only at the end: the region goes as a whole */

/* --- PCI */
typedef int pci_chipset_tag_t;
typedef int pcitag_t;
typedef uint32_t pcireg_t;
typedef int pci_intr_handle_t;
struct pci_attach_args { pci_chipset_tag_t pa_pc; pcitag_t pa_tag; bus_dma_tag_t pa_dmat; pcireg_t pa_id; };
struct pci_matchid { uint16_t pm_vid, pm_pid; };
#define PCI_VENDOR(id) ((id) & 0xffff)
#define PCI_PRODUCT(id) ((id) >> 16 & 0xffff)
#define PCI_COMMAND_STATUS_REG 0x04
#define PCI_COMMAND_INTERRUPT_DISABLE 0x00000400
#define PCI_MAPREG_START 0x10
#define PCI_CAP_PCIEXPRESS 0x10
#define PCI_PCIE_LCSR 0x10
#define PCI_PCIE_LCSR_ASPM_L1 0x00000002
#define PCI_PCIE_DCSR2 0x28
#define PCI_PCIE_DCSR2_LTREN 0x00000400
#define pci_conf_read(c, t, r) phe_iwm_pci_read(r)
#define pci_conf_write(c, t, r, v) phe_iwm_pci_write(r, v)
int pci_get_capability(pci_chipset_tag_t, pcitag_t, int, int *, pcireg_t *);
int pci_mapreg_map(struct pci_attach_args *, int, pcireg_t, int, bus_space_tag_t *, bus_space_handle_t *, bus_addr_t *, bus_size_t *, bus_size_t);
#define pci_mapreg_type(c, t, r) 0
#define pci_intr_map_msix(a, n, h) 1		/* 1 = not there */
#define pci_intr_map_msi(a, h) ((void)(*(h) = 0), 0)
#define pci_intr_map(a, h) 1
#define pci_intr_string(c, h) "one thread"
void *pci_intr_establish(pci_chipset_tag_t, pci_intr_handle_t, int, int (*)(void *), void *, const char *);
int pci_matchbyid(struct pci_attach_args *, const struct pci_matchid *, int);
#define PCI_VENDOR_INTEL 0x8086
#define PCI_PRODUCT_INTEL_WL_7260_1 0x08b1
#define PCI_PRODUCT_INTEL_WL_7260_2 0x08b2
#define PCI_PRODUCT_INTEL_WL_3160_1 0x08b3
#define PCI_PRODUCT_INTEL_WL_3160_2 0x08b4
#define PCI_PRODUCT_INTEL_WL_7265_1 0x095a
#define PCI_PRODUCT_INTEL_WL_7265_2 0x095b
#define PCI_PRODUCT_INTEL_WL_8260_1 0x24f3
#define PCI_PRODUCT_INTEL_WL_8260_2 0x24f4
#define PCI_PRODUCT_INTEL_WL_3168_1 0x24fb
#define PCI_PRODUCT_INTEL_WL_8265_1 0x24fd
#define PCI_PRODUCT_INTEL_WL_9260_1 0x2526
#define PCI_PRODUCT_INTEL_WL_3165_1 0x3165
#define PCI_PRODUCT_INTEL_WL_3165_2 0x3166
#define PCI_PRODUCT_INTEL_WL_9560_3 0x31dc
#define PCI_PRODUCT_INTEL_WL_9560_1 0x9df0
#define PCI_PRODUCT_INTEL_WL_9560_2 0xa370

/* --- devices */
struct device { char dv_xname[16]; };
typedef void *iwm_match_t;			/* (struct cfattach takes the function) */
enum devclass { DV_DULL, DV_IFNET };
struct cfdriver { void **cd_devs; const char *cd_name; enum devclass cd_class; };
struct cfattach {
	size_t ca_devsize;
	int (*ca_match)(struct device *, void *, void *);
	void (*ca_attach)(struct device *, struct device *, void *);
	int (*ca_detach)(struct device *, int);
	int (*ca_activate)(struct device *, int);
};
#define DVACT_QUIESCE 2
#define DVACT_RESUME 4
#define DVACT_WAKEUP 5
void config_mountroot(struct device *, void (*)(struct device *));
extern int cold;

/* --- the network interface: a place for the driver's function pointers and flags */
#define IFNAMSIZ 16
#define IFF_UP 0x1
#define IFF_BROADCAST 0x2
#define IFF_DEBUG 0x4
#define IFF_RUNNING 0x40
#define IFF_SIMPLEX 0x800
#define IFF_MULTICAST 0x8000
#define IFCAP_VLAN_MTU 0x10
#define IF_WIRELESS_DEFAULT_PRIORITY 4
#define LINK_STATE_DOWN 2
#define LINK_STATE_UP 4
#define LINK_STATE_IS_UP(s) ((s) >= LINK_STATE_UP)
#define IF_Mbps(x) ((x) * 1000000ULL)
#define ETHER_ADDR_LEN 6
#define ETHERMTU 1500
#define ETHER_IS_MULTICAST(a) (*(a) & 1)
#define ETHERTYPE_PAE 0x888e
struct sockaddr { uint8_t sa_len, sa_family; char sa_data[14]; };
struct rtentry;
struct ifaddr;
struct ifreq { char ifr_name[IFNAMSIZ]; union { struct sockaddr ifru_addr; caddr_t ifru_data; uint64_t ifru_media; short ifru_flags; } ifr_ifru; };
#define ifr_data ifr_ifru.ifru_data
#define ifr_media ifr_ifru.ifru_media
#define ifr_flags ifr_ifru.ifru_flags
struct ifmediareq { char ifm_name[IFNAMSIZ]; uint64_t ifm_current, ifm_mask, ifm_status, ifm_active; int ifm_count; uint64_t *ifm_ulist; };
struct ifqueue { struct mbuf_list ifq_list; int ifq_oactive; };
struct ifnet {
	void *if_softc;
	char if_xname[IFNAMSIZ];
	int if_flags, if_xflags;
	int if_timer, if_link_state, if_priority, if_capabilities, if_mtu;
	uint64_t if_baudrate, if_ierrors, if_oerrors, if_ipackets, if_opackets;
	caddr_t if_bpf;
	int (*if_output)(struct ifnet *, struct mbuf *, struct sockaddr *, struct rtentry *);
	int (*if_ioctl)(struct ifnet *, u_long, caddr_t);
	void (*if_start)(struct ifnet *);
	void (*if_watchdog)(struct ifnet *);
	struct ifqueue if_snd;
};
struct ether_header { uint8_t ether_dhost[6], ether_shost[6]; uint16_t ether_type; } __packed;
struct arpcom { struct ifnet ac_if; u_int8_t ac_enaddr[ETHER_ADDR_LEN]; };
extern const u_int8_t etheranyaddr[ETHER_ADDR_LEN], etherbroadcastaddr[ETHER_ADDR_LEN];
#define satosin(sa) (sa)
char *ether_sprintf(u_char *);
#define if_attach(i) ((void)0)
#define if_deactivate(i) ((void)0)
#define if_addgroup(i, g) ((void)0)
#define ether_ifattach(i) ((void)0)
#define ether_ifdetach(i) ((void)0)
int if_setlladdr(struct ifnet *, const uint8_t *);
int if_input(struct ifnet *, struct mbuf_list *);
#define ifq_clr_oactive(q) ((void)((q)->ifq_oactive = 0))
#define ifq_set_oactive(q) ((void)((q)->ifq_oactive = 1))
#define ifq_is_oactive(q) ((q)->ifq_oactive)
#define ifq_dequeue(q) ml_dequeue(&(q)->ifq_list)
#define ifq_empty(q) ml_empty(&(q)->ifq_list)

/* requests: only the numbers, no caller uses them here */
#define _IOC(d, g, n, t) ((u_long)((d) | (sizeof(t) & 0x1fff) << 16 | (g) << 8 | (n)))
#define _IOR(g, n, t) _IOC(0x40000000u, g, n, t)
#define _IOW(g, n, t) _IOC(0x80000000u, g, n, t)
#define _IOWR(g, n, t) _IOC(0xc0000000u, g, n, t)
#define SIOCSIFADDR _IOW('i', 12, struct ifreq)
#define SIOCSIFFLAGS _IOW('i', 16, struct ifreq)
#define SIOCSIFMEDIA _IOWR('i', 55, struct ifreq)
#define SIOCGIFMEDIA _IOWR('i', 56, struct ifreq)
#define SIOCADDMULTI _IOW('i', 49, struct ifreq)
#define SIOCDELMULTI _IOW('i', 50, struct ifreq)
#define copyin(u, k, n) EINVAL
#define copyout(k, u, n) EINVAL
#define copyinstr(u, k, n, d) EINVAL
#define suser(p) 0
#define curproc NULL

#include <sys/queue.h>

#endif
