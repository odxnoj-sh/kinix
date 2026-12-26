#include "bsd.h"
#include <net/if_media.h>
#include <net80211/ieee80211_var.h>
#include "nic.h"
#include "../netabi.h"

extern const struct cfattach iwm_ca;
extern struct cfdriver iwm_cd;
static struct ieee80211com *ic;
static uint8_t *address;
static char request[320];
static struct task control;

static int hex(const char *s, uint8_t *out, int n)
{
	for (int i = 0; i < n * 2; i++) {
		int c = s[i], v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (v < 0)
			return -1;
		out[i / 2] = out[i / 2] << 4 | v;
	}
	return 0;
}

static void power(int on)
{
	struct ifnet *ifp = &ic->ic_if;
	if (on)
		ifp->if_flags |= IFF_UP;
	else
		ifp->if_flags &= ~IFF_UP;
	ifp->if_ioctl(ifp, SIOCSIFFLAGS, NULL);
}

static void obey(void *arg)
{
	static struct ieee80211_join join;
	struct ifnet *ifp = arg;
	struct ifreq ifr = { .ifr_data = (caddr_t)&join };
	memset(&join, 0, sizeof(join));
	if (!strcmp(request, "off"))
		power(0);
	else if (!strcmp(request, "on"))
		power(1);
	else if (!strcmp(request, "clear")) {
		join.i_flags = IEEE80211_JOIN_DEL | IEEE80211_JOIN_DEL_ALL;
		ifp->if_ioctl(ifp, SIOCS80211JOIN, (caddr_t)&ifr);
	} else {
		char *name = request + 5;
		if (*name == '-')
			name++;
		else {
			join.i_flags = IEEE80211_JOIN_WPA | IEEE80211_JOIN_WPAPSK;
			join.i_wpaparams.i_enabled = join.i_wpapsk.i_enabled = 1;
			join.i_wpaparams.i_akms = IEEE80211_WPA_AKM_PSK | IEEE80211_WPA_AKM_SHA256_PSK;
			hex(name, join.i_wpapsk.i_psk, 32);
			name += 64;
			if (*name != ' ') {
				join.i_flags |= IEEE80211_JOIN_WPASAE;
				join.i_wpaparams.i_akms |= IEEE80211_WPA_AKM_SAE;
				join.i_wpasae.i_enabled = 1;
				hex(name, join.i_wpasae.i_pt, 64);
				name += 128;
			}
		}
		join.i_len = strlen(++name);
		memcpy(join.i_nwid, name, join.i_len);
		ifp->if_ioctl(ifp, SIOCS80211JOIN, (caddr_t)&ifr);
	}
	explicit_bzero(&join, sizeof(join));
	explicit_bzero(request, sizeof(request));
}

static int wifi_control(const char *s)
{
	uint8_t key[64];
	if (request[0])
		return -4096;
	if (!strncmp(s, "join ", 5)) {
		const char *name = s + 5;
		if (*name == '-')
			name++;
		else if (hex(name, key, 32))
			return -1;
		else if (*(name += 64) != ' ') {
			if (hex(name, key, 64))
				return -1;
			name += 128;
		}
		if (*name++ != ' ' || !*name || strlen(name) > IEEE80211_NWID_LEN)
			return -1;
	} else if (strcmp(s, "on") && strcmp(s, "off") && strcmp(s, "clear"))
		return -1;
	strlcpy(request, s, sizeof(request));
	task_add(systq, &control);
	bsd_run();
	return 0;
}

static const char *security(struct ieee80211_node *ni)
{
	if (!(ni->ni_capinfo & IEEE80211_CAPINFO_PRIVACY))
		return "open";
	if (ni->ni_rsnakms & (IEEE80211_AKM_PSK | IEEE80211_AKM_SHA256_PSK))
		return ni->ni_rsnprotos & IEEE80211_PROTO_RSN ? "wpa2" : "wpa";
	return ni->ni_rsnakms & IEEE80211_AKM_SAE ? "wpa3" : ni->ni_rsnakms ? "8021x" : "wep";
}

static int describe(struct ieee80211_node *ni, char *out, size_t cap)
{
	char name[IEEE80211_NWID_LEN + 1];
	for (int i = 0; i < ni->ni_esslen; i++)
		name[i] = ni->ni_essid[i] < 32 || ni->ni_essid[i] == 127 ? '?' : ni->ni_essid[i];
	name[ni->ni_esslen] = 0;
	return snprintf(out, cap, "%d%% %u %s %s %s\n", ic->ic_max_rssi ? ni->ni_rssi * 100 / ic->ic_max_rssi : ni->ni_rssi,
	    ni->ni_chan == IEEE80211_CHAN_ANYC ? 0 : ieee80211_chan2ieee(ic, ni->ni_chan), security(ni), ether_sprintf(ni->ni_bssid), name);
}

static int wifi_text(char *out, size_t cap)
{
	static const char *const states[] = { "off", "scanning", "authenticating", "associating", "connected" };
	struct ieee80211_node *ni;
	size_t n = 0;
	int up = LINK_STATE_IS_UP(ic->ic_if.if_link_state);
	n += snprintf(out, cap, "state %s\n", ic->ic_state == IEEE80211_S_RUN && !up ? "authenticating" : states[ic->ic_state]);
	if (ic->ic_state > IEEE80211_S_SCAN) {
		n += snprintf(out + n, cap - n, "network ");
		n += describe(ic->ic_bss, out + n, cap - n);
	}
	RBT_FOREACH(ni, ieee80211_tree, &ic->ic_tree)
		if (ni->ni_esslen && ni->ni_essid[0] && n + 96 < cap)
			n += describe(ni, out + n, cap - n);
	return n;
}

static int wifi_start(const struct pcidev *d, uchar *mac)
{
	if (!(ic = (struct ieee80211com *)bsd_attach(&iwm_ca, &iwm_cd, d)))
		return -1;
	address = mac;
	task_set(&control, obey, &ic->ic_if);
	return 0;
}

static int wifi_send(const void *p, uint n)
{
	return bsd_send(&ic->ic_if, p, n);
}

static int wifi_receive(void *p)
{
	return bsd_receive(&ic->ic_if, p, NIC_FRAME);
}

static int wifi_link(void)
{
	memcpy(address, ic->ic_myaddr, 6);
	return LINK_STATE_IS_UP(ic->ic_if.if_link_state);
}

static int wifi_interrupt(void)
{
	return bsd_interrupt(ic->ic_if.if_softc);
}

const struct nic wifi = { "iwm", wifi_start, wifi_send, wifi_receive, wifi_link, wifi_interrupt, wifi_control, wifi_text };
