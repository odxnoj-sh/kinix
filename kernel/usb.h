#ifndef AMD64_USB_H
#define AMD64_USB_H
#include "platform.h"
#include "../abi.h"
#include "pci.h"

#define DEVICES 16
#define PIPES 4
enum { KEYBOARD=1, MOUSE, STORAGE=8, HUB };
struct usbdev;
struct pipe {
	uint8_t report[64] __attribute__((aligned(64)));
	uint8_t held[8];
	unsigned id,size,interval,interface,protocol,halted;
};
struct usbhost {
	int (*open)(struct usbdev *);
	int (*resize)(struct usbdev *,unsigned);
	int (*ready)(struct usbdev *);
	void (*close)(struct usbdev *);
	int (*request)(struct usbdev *,uint64_t,unsigned);
	int (*bulk)(struct usbdev *,struct pipe *,void *,unsigned);
	void (*listen)(struct usbdev *,struct pipe *);
	int (*restart)(struct usbdev *,struct pipe *);
	void (*poll)(struct usbhost *);
	int alive;
};
struct usbdev {
	struct pipe pipe[PIPES];
	struct usbhost *hc;
	struct usbdev *parent;
	unsigned port,root,route,depth,slot,speed,translator,pipes,ports,changed;
};
extern struct usbdev devices[DEVICES];
extern uint8_t usbbuffer[512];
struct usbhost *ehci_start(const struct pcidev *);
struct usbhost *xhci_start(const struct pcidev *);
void usb_attach(struct usbhost *,struct usbdev *,unsigned,unsigned);
void usb_unplug(struct usbhost *,struct usbdev *,unsigned);
void usb_report(struct usbdev *,struct pipe *,unsigned,int);
#endif
