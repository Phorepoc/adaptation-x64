/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_bsd.c -- the functions behind phe_iwm_bsd.h: memory, mbufs, DMA maps, time-outs, tasks and sleep for the OpenBSD iwm driver in one thread. */
#include "phe_iwm_bsd.h"
#include "phe_iwm_int.h"

/* --- the DMA region: descriptor rings and firmware buffers from the front, 4096-byte frame buffers after them, one by one as they are needed */
static const size_t KRegion = 5u << 20;
static uint8_t *region_va;
static uint64_t region_pa;
static size_t region_used;

static int
region_init(void)
{
	void *va;

	if (region_va != NULL)
		return 0;
	if (phe_iwm_dma_region(KRegion, &va, &region_pa) != 0)
		return ENOMEM;
	region_va = va;
	return 0;
}

static uint8_t *
region_take(size_t size, size_t align)
{
	size_t at;

	if (region_init() != 0)
		return NULL;
	at = (region_used + align - 1) & ~(align - 1);		/* the region starts on a page; nothing asks for more than 4096 */
	if (align > 4096 || at + size > KRegion)
		return NULL;
	region_used = at + size;
	return region_va + at;
}

void
phe_iwm_mem(unsigned int *used, unsigned int *size)
{
	*used = region_used;
	*size = KRegion;
}

int
bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t size, bus_size_t align, bus_size_t boundary, bus_dma_segment_t *seg, int n, int *rn, int flags)
{
	uint8_t *p = region_take(size, align ? align : 16);

	if (p == NULL)
		return ENOMEM;
	seg->ds_addr = region_pa + (p - region_va);
	seg->ds_len = size;
	*rn = 1;
	return 0;
}

int
bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *seg, int n, size_t size, caddr_t *va, int flags)
{
	*va = (caddr_t)region_va + (seg->ds_addr - region_pa);
	return 0;
}

int
bus_dmamap_create(bus_dma_tag_t t, bus_size_t size, int nsegs, bus_size_t maxseg, bus_size_t boundary, int flags, bus_dmamap_t *map)
{
	*map = phe_iwm_malloc(sizeof(**map), M_ZERO);
	return *map ? 0 : ENOMEM;
}

void
bus_dmamap_destroy(bus_dma_tag_t t, bus_dmamap_t map)
{
	phe_iwm_free(map, sizeof(*map));
}

int
bus_dmamap_load(bus_dma_tag_t t, bus_dmamap_t map, void *va, bus_size_t size, void *proc, int flags)
{
	const size_t at = (uint8_t *)va - region_va;

	if (region_va == NULL || (uint8_t *)va < region_va || at + size > KRegion) {
		printf("iwm: a buffer the chip cannot reach\n");
		return EINVAL;
	}
	map->dm_segs[0].ds_addr = region_pa + at;
	map->dm_segs[0].ds_len = size;
	map->dm_nsegs = 1;
	map->dm_mapsize = size;
	return 0;
}

int
bus_dmamap_load_mbuf(bus_dma_tag_t t, bus_dmamap_t map, struct mbuf *m, int flags)
{
	if (m->m_next != NULL)
		return EFBIG;					/* one buffer a frame here: the caller makes it one (m_defrag) */
	return bus_dmamap_load(t, map, m->m_data, m->m_len, NULL, flags);
}

void
bus_dmamap_unload(bus_dma_tag_t t, bus_dmamap_t map)
{
	map->dm_nsegs = 0;
	map->dm_mapsize = 0;
}

/* --- the kernel's heap */
void *
phe_iwm_malloc(size_t n, int flags)
{
	return phe_iwm_heap_alloc(n);
}

static const u_char *fw_data;			/* the firmware stays where the board has it */

void
phe_iwm_free(void *p, size_t n)
{
	if (p != NULL && p != (void *)(uintptr_t)fw_data)
		phe_iwm_heap_free(p);
}

int
loadfirmware(const char *name, u_char **data, size_t *size)
{
	const char *file = phe_iwm_firmware_name(name);

	fw_data = phe_iwm_firmware(file, size);
	if (fw_data == NULL)
		return ENOENT;
	*data = (u_char *)(uintptr_t)fw_data;
	return 0;
}

/* --- mbufs */
struct phe_cluster {
	struct phe_cluster *next;
	uint8_t *buf;
	int refs;
};
static const u_int KCluster = 4096;
static struct phe_cluster *free_clusters;
static struct mbuf *free_mbufs;
unsigned int phe_iwm_no_buffer;

static struct phe_cluster *
cluster_get(void)
{
	struct phe_cluster *c = free_clusters;
	uint8_t *p;

	if (c != NULL) {
		free_clusters = c->next;
	} else {
		p = region_take(KCluster, KCluster);
		if (p == NULL || (c = phe_iwm_heap_alloc(sizeof(*c))) == NULL) {
			phe_iwm_no_buffer++;
			return NULL;
		}
		c->buf = p;
	}
	c->refs = 1;
	c->next = NULL;
	return c;
}

struct mbuf *
m_gethdr(int how, int type)
{
	struct mbuf *m = free_mbufs;

	if (m != NULL) {
		free_mbufs = m->m_next;
		memset(m, 0, sizeof(*m));
	} else
		m = phe_iwm_heap_alloc(sizeof(*m));
	if (m != NULL)
		m->m_flags = M_PKTHDR;
	return m;
}

/* As MCLGETL: a buffer for m, or an mbuf with a buffer; a failure leaves m without M_EXT */
struct mbuf *
phe_iwm_mclget(struct mbuf *m, u_int size)
{
	struct mbuf *m0 = m;
	struct phe_cluster *c;

	if (size > KCluster)
		return NULL;
	if (m == NULL && (m = m_gethdr(M_DONTWAIT, MT_DATA)) == NULL)
		return NULL;
	c = cluster_get();
	if (c == NULL) {
		if (m0 == NULL)
			m_freem(m);
		return NULL;
	}
	m->m_cl = c;
	m->m_data = m->m_ext.ext_buf = (caddr_t)c->buf;
	m->m_ext.ext_size = size;
	m->m_flags |= M_EXT;
	return m;
}

struct mbuf *
m_freem(struct mbuf *m)
{
	struct mbuf *n;

	for (; m != NULL; m = n) {
		n = m->m_next;
		if (m->m_flags & M_PHE_TX) {
			m->m_flags &= ~M_PHE_TX;
			phe_iwm_tx_freed(m->m_pkthdr.ph_cookie);
		}
		if (m->m_cl != NULL && --m->m_cl->refs == 0) {
			m->m_cl->next = free_clusters;
			free_clusters = m->m_cl;
		}
		m->m_cl = NULL;
		m->m_next = free_mbufs;
		free_mbufs = m;
	}
	return NULL;
}

void
m_adj(struct mbuf *m, int n)
{
	const u_int len = n < 0 ? -n : n;

	KASSERT(m->m_next == NULL);
	if (len > m->m_len)
		n = n < 0 ? -(int)m->m_len : (int)m->m_len;
	if (n >= 0) {
		m->m_data += n;
		m->m_len -= n;
		m->m_pkthdr.len -= n;
	} else {
		m->m_len += n;
		m->m_pkthdr.len += n;
	}
}

/* The same bytes in a second mbuf: the buffer is shared */
struct mbuf *
m_copym(struct mbuf *m, int off, int len, int how)
{
	struct mbuf *n;

	KASSERT(m->m_next == NULL && off == 0 && len == M_COPYALL);
	n = m_gethdr(how, MT_DATA);
	if (n == NULL)
		return NULL;
	*n = *m;
	n->m_nextpkt = NULL;
	n->m_flags &= ~M_PHE_TX;
	if (n->m_cl != NULL)
		n->m_cl->refs++;
	return n;
}

struct mbuf *
m_pullup(struct mbuf *m, int len)
{
	if ((int)m->m_len >= len)
		return m;
	m_freem(m);
	return NULL;
}

int
m_defrag(struct mbuf *m, int how)
{
	return m->m_next == NULL ? 0 : ENOBUFS;			/* frames come in one buffer (phe_iwm.c makes them) */
}

void
ml_init(struct mbuf_list *l)
{
	l->ml_head = l->ml_tail = NULL;
	l->ml_len = 0;
}

void
ml_enqueue(struct mbuf_list *l, struct mbuf *m)
{
	m->m_nextpkt = NULL;
	if (l->ml_tail != NULL)
		l->ml_tail->m_nextpkt = m;
	else
		l->ml_head = m;
	l->ml_tail = m;
	l->ml_len++;
}

struct mbuf *
ml_dequeue(struct mbuf_list *l)
{
	struct mbuf *m = l->ml_head;

	if (m != NULL) {
		l->ml_head = m->m_nextpkt;
		if (l->ml_head == NULL)
			l->ml_tail = NULL;
		m->m_nextpkt = NULL;
		l->ml_len--;
	}
	return m;
}

u_int
ml_purge(struct mbuf_list *l)
{
	u_int n = l->ml_len;
	struct mbuf *m;

	while ((m = ml_dequeue(l)) != NULL)
		m_freem(m);
	return n;
}

/* --- time-outs */
static struct timeout *timeouts;		/* the next one first */

void
timeout_set(struct timeout *t, void (*fn)(void *), void *arg)
{
	t->to_fn = fn;
	t->to_arg = arg;
	t->to_next = NULL;
	t->to_on = 0;
}

int
timeout_del(struct timeout *t)
{
	struct timeout **p;

	if (!t->to_on)
		return 0;
	for (p = &timeouts; *p != NULL; p = &(*p)->to_next)
		if (*p == t) {
			*p = t->to_next;
			break;
		}
	t->to_on = 0;
	return 1;
}

int
timeout_add_usec(struct timeout *t, int us)
{
	const int was = timeout_del(t);
	struct timeout **p;

	t->to_due = phe_iwm_time_us() + (us > 0 ? us : 0);
	for (p = &timeouts; *p != NULL && (*p)->to_due <= t->to_due; p = &(*p)->to_next)
		;
	t->to_next = *p;
	*p = t;
	t->to_on = 1;
	return !was;
}

int timeout_add_msec(struct timeout *t, int ms) { return timeout_add_usec(t, ms * 1000); }
int timeout_add_sec(struct timeout *t, int s) { return timeout_add_usec(t, s * 1000000); }

static void
run_timeouts(void)
{
	const uint64_t now = phe_iwm_time_us();
	struct timeout *t;

	while ((t = timeouts) != NULL && t->to_due <= now) {
		timeouts = t->to_next;
		t->to_on = 0;
		t->to_fn(t->to_arg);
	}
}

void
getmicrouptime(struct timeval *tv)
{
	const uint64_t us = phe_iwm_time_us();

	tv->tv_sec = us / 1000000;
	tv->tv_usec = us % 1000000;
}

/* --- tasks: each queue runs its own one after the other; a task of another queue may run while one sleeps, only where the driver waits for it */
struct taskq { struct task *head; int busy; };
static struct taskq queues[3];
static int nqueues = 1;
struct taskq *const systq = &queues[0];

struct taskq *
taskq_create(const char *name, unsigned int threads, int ipl, unsigned int flags)
{
	return nqueues < (int)nitems(queues) ? &queues[nqueues++] : NULL;
}

void
task_set(struct task *t, void (*fn)(void *), void *arg)
{
	t->t_func = fn;
	t->t_arg = arg;
	t->t_next = NULL;
	t->t_on = 0;
}

int
task_add(struct taskq *q, struct task *t)
{
	struct task **p;

	if (t->t_on)
		return 0;
	for (p = &q->head; *p != NULL; p = &(*p)->t_next)
		;
	t->t_next = NULL;
	*p = t;
	t->t_on = 1;
	return 1;
}

int
task_del(struct taskq *q, struct task *t)
{
	struct task **p;

	if (!t->t_on)
		return 0;
	for (p = &q->head; *p != NULL; p = &(*p)->t_next)
		if (*p == t) {
			*p = t->t_next;
			break;
		}
	t->t_on = 0;
	return 1;
}

static int
run_tasks(void)
{
	int i, ran = 0;
	struct task *t;

	for (i = 0; i < nqueues; i++) {
		if (queues[i].busy)
			continue;
		queues[i].busy = 1;
		while ((t = queues[i].head) != NULL) {
			queues[i].head = t->t_next;
			t->t_on = 0;
			t->t_func(t->t_arg);
			ran = 1;
		}
		queues[i].busy = 0;
	}
	return ran;
}

/* --- sleep and wakeup */
struct sleeper { const volatile void *ident; int woken; struct sleeper *next; };
static struct sleeper *sleepers;
static int (*intr_fn)(void *);
static void *intr_arg;
unsigned int phe_iwm_intr_count;

void *
pci_intr_establish(pci_chipset_tag_t c, pci_intr_handle_t h, int level, int (*fn)(void *), void *arg, const char *name)
{
	intr_arg = arg;
	intr_fn = fn;
	return &intr_fn;
}

static void
run_interrupt(void)
{
	if (intr_fn != NULL && phe_iwm_intr_wanted() && intr_fn(intr_arg))
		phe_iwm_intr_count++;
}

void
wakeup(const volatile void *ident)
{
	struct sleeper *s;

	for (s = sleepers; s != NULL; s = s->next)
		if (s->ident == ident)
			s->woken = 1;
}

int
tsleep_nsec(const volatile void *ident, int prio, const char *why, uint64_t ns)
{
	struct sleeper s = { ident, 0, sleepers };
	const uint64_t start = phe_iwm_time_us();
	const uint64_t limit = ns == INFSLP ? UINT64_MAX : ns / 1000;
	uint64_t gone;

	sleepers = &s;
	for (;;) {
		run_interrupt();
		run_timeouts();
		if (phe_iwm_waits_for_task(ident))
			run_tasks();
		if (s.woken)
			break;
		gone = phe_iwm_time_us() - start;
		if (gone >= limit)
			break;
		phe_iwm_wait_us(limit - gone < 1000 ? (unsigned int)(limit - gone) : 1000);	/* also without an interrupt: a look each ms */
	}
	sleepers = s.next;
	return s.woken ? 0 : EWOULDBLOCK;
}

void
refcnt_finalize(struct refcnt *r, const char *why)
{
	r->r_refs--;
	while (r->r_refs > 0) {
		run_tasks();
		if (r->r_refs > 0 && tsleep_nsec(r, 0, why, SEC_TO_NSEC(1)) != 0) {
			printf("iwm: %u references left (%s)\n", r->r_refs, why);
			r->r_refs = 0;
		}
	}
}

/* One pass: the interrupt causes, the time-outs that are due, the waiting tasks. Returns the microseconds until the next time-out */
unsigned int
phe_iwm_work(void)
{
	uint64_t now;

	do {
		run_interrupt();
		run_timeouts();
	} while (run_tasks());
	if (timeouts == NULL)
		return 1000000;
	now = phe_iwm_time_us();
	return timeouts->to_due <= now ? 1 : timeouts->to_due - now > 1000000 ? 1000000 : (unsigned int)(timeouts->to_due - now);
}

/* --- PCI */
int
pci_get_capability(pci_chipset_tag_t c, pcitag_t t, int cap, int *offp, pcireg_t *valp)
{
	int at, n;
	uint32_t v;

	if ((phe_iwm_pci_read(PCI_COMMAND_STATUS_REG) & 0x00100000) == 0)
		return 0;
	at = phe_iwm_pci_read(0x34) & 0xfc;
	for (n = 0; at >= 0x40 && n < 48; n++) {
		v = phe_iwm_pci_read(at);
		if ((int)(v & 0xff) == cap) {
			if (offp != NULL)
				*offp = at;
			if (valp != NULL)
				*valp = v;
			return 1;
		}
		at = v >> 8 & 0xfc;
	}
	return 0;
}

int
pci_matchbyid(struct pci_attach_args *pa, const struct pci_matchid *id, int n)
{
	for (; n > 0; n--, id++)
		if (id->pm_vid == PCI_VENDOR(pa->pa_id) && id->pm_pid == PCI_PRODUCT(pa->pa_id))
			return 1;
	return 0;
}

/* --- text */
const u_int8_t etheranyaddr[ETHER_ADDR_LEN];
const u_int8_t etherbroadcastaddr[ETHER_ADDR_LEN] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
int cold;

static size_t
put(char *o, size_t n, size_t at, char c)
{
	if (at + 1 < n)
		o[at] = c;
	return at + 1;
}

static size_t
put_number(char *o, size_t n, size_t at, uint64_t v, unsigned int base, int width, char fill, int neg)
{
	char d[24];
	int k = 0;

	do
		d[k++] = "0123456789abcdef"[v % base];
	while ((v /= base) != 0);
	if (neg && fill == '0')
		at = put(o, n, at, '-');
	for (width -= k + neg; width > 0; width--)
		at = put(o, n, at, fill);
	if (neg && fill != '0')
		at = put(o, n, at, '-');
	while (k > 0)
		at = put(o, n, at, d[--k]);
	return at;
}

static int
format(char *o, size_t n, const char *f, va_list ap)
{
	size_t at = 0;
	char fill;
	const char *s;
	int width, prec, longs;
	int64_t i;

	for (; *f; f++) {
		if (*f != '%') {
			at = put(o, n, at, *f);
			continue;
		}
		fill = ' ';
		width = longs = 0;
		prec = -1;
		for (f++; *f == '#' || *f == '-' || *f == '+' || *f == ' '; f++)
			if (*f == '#' && (f[1] == 'x' || f[1] == 'l')) {
				at = put(o, n, at, '0');
				at = put(o, n, at, 'x');
			}
		if (*f == '0')
			fill = *f++;
		if (*f == '*') {
			width = va_arg(ap, int);
			f++;
		}
		while (*f >= '0' && *f <= '9')
			width = width * 10 + *f++ - '0';
		if (*f == '.') {
			prec = 0;
			f++;
			if (*f == '*') {
				prec = va_arg(ap, int);
				f++;
			}
			while (*f >= '0' && *f <= '9')
				prec = prec * 10 + *f++ - '0';
		}
		for (; *f == 'l' || *f == 'z' || *f == 'h'; f++)
			longs += *f == 'z' ? 1 : *f == 'l';
		switch (*f) {
		case 'd':
		case 'i':
			i = longs > 1 ? va_arg(ap, long long) : longs ? va_arg(ap, long) : va_arg(ap, int);
			at = put_number(o, n, at, i < 0 ? -(uint64_t)i : (uint64_t)i, 10, width, fill, i < 0);
			break;
		case 'u':
		case 'x':
		case 'X':
			at = put_number(o, n, at, longs > 1 ? va_arg(ap, unsigned long long) : longs ? va_arg(ap, unsigned long) :
			    va_arg(ap, unsigned int), *f == 'u' ? 10 : 16, width, fill, 0);
			break;
		case 'p':
			at = put_number(o, n, at, (uintptr_t)va_arg(ap, void *), 16, width, fill, 0);
			break;
		case 'c':
			at = put(o, n, at, (char)va_arg(ap, int));
			break;
		case 's':
			s = va_arg(ap, const char *);
			for (s = s ? s : "(null)"; *s && prec != 0; s++, prec--)
				at = put(o, n, at, *s);
			break;
		case '%':
			at = put(o, n, at, '%');
			break;
		default:
			f--;
			break;
		}
	}
	if (n > 0)
		o[at < n ? at : n - 1] = 0;
	return (int)at;
}

int
phe_iwm_vsnprintf(char *o, size_t n, const char *f, va_list ap)
{
	return format(o, n, f, ap);
}

int
phe_iwm_snprintf(char *o, size_t n, const char *f, ...)
{
	va_list ap;
	int r;

	va_start(ap, f);
	r = format(o, n, f, ap);
	va_end(ap);
	return r;
}

int
phe_iwm_printf(const char *f, ...)
{
	char b[200];
	va_list ap;
	int r;

	va_start(ap, f);
	r = format(b, sizeof(b), f, ap);
	va_end(ap);
	phe_iwm_puts(b);
	return r;
}

/* The driver found itself broken: the chip is left alone for good, the rest of the system goes on */
void
phe_iwm_panic(const char *f, ...)
{
	char b[200];
	va_list ap;

	va_start(ap, f);
	format(b, sizeof(b), f, ap);
	va_end(ap);
	phe_iwm_puts("iwm: stopped for good: ");
	phe_iwm_puts(b);
	phe_iwm_puts("\n");
	phe_iwm_silence();
	phe_iwm_sta_panic();
	for (;;)
		phe_iwm_wait_us(1000000);
}

char *
ether_sprintf(u_char *a)
{
	static char b[18];

	phe_iwm_snprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
	return b;
}
