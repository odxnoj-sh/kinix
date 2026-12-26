#include "bsd.h"
#include "nic.h"

extern const struct cfattach em_ca, re_pci_ca;
extern struct cfdriver em_cd, re_cd;

static struct ifnet *start(const struct cfattach *ca, const struct cfdriver *driver, const struct pcidev *d, uchar *mac)
{
	struct ifnet *ifp = bsd_attach(ca, driver, d);
	if (!ifp)
		return NULL;
	memcpy(mac, ((struct arpcom *)ifp)->ac_enaddr, 6);
	ifp->if_flags |= IFF_UP;
	ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);
	return ifp;
}

#define PORT(port, family, attach) \
static struct ifnet *port##_if; \
static int port##_start(const struct pcidev *d, uchar *mac) { return (port##_if = start(&attach, &family##_cd, d, mac)) ? 0 : -1; } \
static int port##_send(const void *p, uint n) { return bsd_send(port##_if, p, n); } \
static int port##_receive(void *p) { return bsd_receive(port##_if, p, NIC_FRAME); } \
static int port##_link(void) { return LINK_STATE_IS_UP(port##_if->if_link_state); } \
static int port##_interrupt(void) { return bsd_interrupt(port##_if->if_softc); } \
const struct nic port = { .name = #family, .start = port##_start, .send = port##_send, .receive = port##_receive, \
	.link = port##_link, .interrupt = port##_interrupt }

PORT(em, em, em_ca);
PORT(em1, em, em_ca);
PORT(re, re, re_pci_ca);
PORT(re1, re, re_pci_ca);
