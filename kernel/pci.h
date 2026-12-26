#ifndef PCI_H
#define PCI_H
struct pcidev {
	uint bus, slot, fn, vendor, device, class;
};
#define PCI_MAX 64
extern struct pcidev pcidevs[PCI_MAX];
extern uint pcicount, pciomitted;
uint pciread(const struct pcidev *, uint);
void pciwrite(const struct pcidev *, uint, uint);
void pcicommand(const struct pcidev *, uint);
const struct pcidev *pcibridge(const struct pcidev *);
const struct pcidev *pcifind(uint, const struct pcidev *);
void pciscan(void);
#define PCI_LINE 26
void pciline(const struct pcidev *, char *);
#endif
