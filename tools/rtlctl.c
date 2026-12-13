//
//  rtlctl.c
//  RTL8852AU-macOS
//
//  Controls the kext from Terminal:
//
//    sudo rtlctl connect "Network name"   (prompts for the password)
//    pbpaste | sudo rtlctl connect "Network name" -   (clipboard)
//    sudo rtlctl disconnect
//    rtlctl status
//    rtlctl scan                            (networks seen in the last scan)
//
//  The password never leaves this program: the WPA2 key is derived here
//  (PMK = PBKDF2-SHA1(password, SSID, 4096 iterations, 32 bytes)) and
//  only that key is sent to the kext.
//
//  SPDX-License-Identifier: GPL-2.0-only
//

#include <CommonCrypto/CommonKeyDerivation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <readpassphrase.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static io_service_t find_kext(void)
{
	io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault,
						     IOServiceMatching("RTL8852AU"));
	if (s == IO_OBJECT_NULL)
		fprintf(stderr, "RTL8852AU kext not found (adapter plugged in? \"TP-Link\" CD ejected?)\n");
	return s;
}

static long get_num(io_service_t s, const char *key)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef v = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
	long n = -1;

	if (v != NULL && CFGetTypeID(v) == CFNumberGetTypeID())
		CFNumberGetValue(v, kCFNumberLongType, &n);
	else if (v != NULL && CFGetTypeID(v) == CFBooleanGetTypeID())
		n = CFBooleanGetValue(v) ? 1 : 0;
	if (v != NULL)
		CFRelease(v);
	CFRelease(k);
	return n;
}

static int get_str(io_service_t s, const char *key, char *out, size_t len)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
	CFTypeRef v = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
	int ok = 0;

	out[0] = '\0';
	if (v != NULL && CFGetTypeID(v) == CFStringGetTypeID())
		ok = CFStringGetCString(v, out, (CFIndex)len, kCFStringEncodingUTF8);
	if (v != NULL)
		CFRelease(v);
	CFRelease(k);
	return ok;
}

static void print_status(io_service_t s)
{
	char state[64], err[128], ssid[64], bssid[32];

	get_str(s, "RTL Link State Name", state, sizeof(state));
	get_str(s, "RTL Link Error Name", err, sizeof(err));
	get_str(s, "RTL Link SSID", ssid, sizeof(ssid));
	get_str(s, "RTL Link BSSID", bssid, sizeof(bssid));

	printf("State       : %s\n", state[0] ? state : "?");
	if (ssid[0])
		printf("Network     : %s (%s, channel %ld)\n", ssid, bssid,
		       get_num(s, "RTL Link Channel"));
	if (get_num(s, "RTL Link Error") > 0)
		printf("Error       : %s (code %ld)\n", err,
		       get_num(s, "RTL Link Status Code"));
	if (get_num(s, "RTL Link AID") > 0)
		printf("AID         : %ld\n", get_num(s, "RTL Link AID"));
	printf("Frames      : %ld sent, %ld EAPOL received, %ld data received, "
	       "%ld decrypted\n",
	       get_num(s, "RTL Link TX Frames"), get_num(s, "RTL Link EAPOL RX"),
	       get_num(s, "RTL Link RX Data"), get_num(s, "RTL Link RX Decrypted"));

	char bsd[32];
	if (get_str(s, "RTL BSD Name", bsd, sizeof(bsd)))
		printf("Interface   : %s (%s)\n", bsd,
		       get_num(s, "RTL Net Enabled") == 1 ? "active" : "inactive");
	{
		char cc[8] = "";
		get_str(s, "RTL Country", cc, sizeof(cc));
		printf("Region      : %s (domain 0x%02lx, adapter 0x%02lx)\n",
		       cc[0] ? cc : "not set", get_num(s, "RTL Regulatory Domain"),
		       get_num(s, "RTL Regulatory Domain EFUSE"));
	}
	if (get_num(s, "RTL Link Rate") > 0) {
		char mode[32] = "";
		get_str(s, "RTL Link Mode", mode, sizeof(mode));
		printf("Mode        : %s, %ld MHz, %ld stream(s), up to %ld Mb/s\n",
		       mode, get_num(s, "RTL Link Width"),
		       get_num(s, "RTL Link Streams"), get_num(s, "RTL Link Rate"));
		long rssi = (long)(int)get_num(s, "RTL Link RSSI");
		long txr = get_num(s, "RTL Link TX Rate");
		if (rssi < 0 || txr > 0)
			printf("Live        : %ld dBm, %ld.%ld Mb/s now, %ld %% retries\n",
			       rssi, txr / 10, txr % 10, get_num(s, "RTL Link Retry"));
		{
			char rb[24] = "";
			get_str(s, "RTL Roam Candidate", rb, sizeof(rb));
			printf("Roaming     : %ld check(s)", get_num(s, "RTL Roam Scans"));
			if (get_num(s, "RTL Roam Seq") > 0)
				printf(", stronger AP %s at %ld dBm", rb,
				       (long)(int)get_num(s, "RTL Roam Candidate RSSI"));
			printf("\n");
		}
		printf("Aggregation : TX %s, RX sessions 0x%lx, %ld A-MSDU received\n",
		       get_num(s, "RTL TX Aggregation") ? "on" : "off",
		       get_num(s, "RTL RX BA Sessions"), get_num(s, "RTL RX AMSDU"));
	}
	printf("Data        : %ld sent (%ld dropped), %ld received (%ld dropped), "
	       "%ld group key renewals\n",
	       get_num(s, "RTL Data TX"), get_num(s, "RTL Data TX Dropped"),
	       get_num(s, "RTL Data RX"), get_num(s, "RTL Data RX Dropped"),
	       get_num(s, "RTL GTK Rekeys"));
}

static int send_props(io_service_t s, CFDictionaryRef d)
{
	kern_return_t kr = IORegistryEntrySetCFProperties(s, d);

	if (kr == kIOReturnNotPrivileged) {
		fprintf(stderr, "Permission denied: run again with sudo.\n");
		return 1;
	}
	if (kr == kIOReturnNotReady) {
		fprintf(stderr, "The adapter is not ready yet, try again in a few seconds.\n");
		return 1;
	}
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "Kext error: 0x%x\n", kr);
		return 1;
	}
	return 0;
}

/* mode: 0 = ask for the password, 1 = password on stdin, 2 = open network */
static int cmd_connect(io_service_t s, const char *ssid, int mode,
		       const char *bssid)
{
	char pass[128];
	uint8_t pmk[32];
	size_t plen, slen = strlen(ssid);
	int rc;

	if (slen == 0 || slen > 32) {
		fprintf(stderr, "Invalid network name (1 to 32 bytes).\n");
		return 1;
	}
	if (mode == 2) {
		pass[0] = '\0';
	} else if (mode == 1) {
		/* e.g. pbpaste | sudo rtlctl connect "SSID" - */
		if (fgets(pass, sizeof(pass), stdin) == NULL) {
			fprintf(stderr, "No password on standard input.\n");
			return 1;
		}
		pass[strcspn(pass, "\r\n")] = '\0';
	} else if (readpassphrase("Wi-Fi password: ", pass, sizeof(pass),
				  RPP_REQUIRE_TTY) == NULL) {
		fprintf(stderr, "Could not read the password.\n");
		return 1;
	}
	plen = strlen(pass);
	if (mode != 2 && (plen < 8 || plen > 63)) {
		memset(pass, 0, sizeof(pass));
		fprintf(stderr, "A WPA2 password is 8 to 63 characters long.\n");
		return 1;
	}

	if (mode != 2)
		CCKeyDerivationPBKDF(kCCPBKDF2, pass, plen, (const uint8_t *)ssid,
				     slen, kCCPRFHmacAlgSHA1, 4096, pmk, sizeof(pmk));
	memset(pass, 0, sizeof(pass));

	CFStringRef kSsid = CFSTR("SSID"), kPmk = CFSTR("PMK");
	CFStringRef vSsid = CFStringCreateWithBytes(NULL, (const UInt8 *)ssid,
						    (CFIndex)slen,
						    kCFStringEncodingUTF8, false);
	CFDataRef vPmk = mode == 2 ? NULL : CFDataCreate(NULL, pmk, sizeof(pmk));
	memset(pmk, 0, sizeof(pmk));
	if (vSsid == NULL || (mode != 2 && vPmk == NULL)) {
		fprintf(stderr, "Network name is not UTF-8.\n");
		return 1;
	}

	/* optional access point: "aa:bb:cc:dd:ee:ff" */
	unsigned int bb[6];
	uint8_t b6[6];
	CFDataRef vBssid = NULL;
	if (bssid != NULL) {
		if (sscanf(bssid, "%x:%x:%x:%x:%x:%x", &bb[0], &bb[1], &bb[2],
			   &bb[3], &bb[4], &bb[5]) != 6) {
			fprintf(stderr, "BSSID: aa:bb:cc:dd:ee:ff\n");
			if (vPmk != NULL)
				CFRelease(vPmk);
			CFRelease(vSsid);
			return 1;
		}
		for (int i = 0; i < 6; i++)
			b6[i] = (uint8_t)bb[i];
		vBssid = CFDataCreate(NULL, b6, 6);
	}
	const void *rk[3], *rv[3];
	CFIndex nk = 0;
	rk[nk] = kSsid; rv[nk++] = vSsid;
	if (mode != 2) { rk[nk] = kPmk; rv[nk++] = vPmk; }
	if (vBssid != NULL) { rk[nk] = CFSTR("BSSID"); rv[nk++] = vBssid; }
	CFDictionaryRef req = CFDictionaryCreate(NULL, rk, rv, nk,
						 &kCFTypeDictionaryKeyCallBacks,
						 &kCFTypeDictionaryValueCallBacks);
	const void *k[] = { CFSTR("RTL Connect") };
	const void *v[] = { req };
	CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 1,
					       &kCFTypeDictionaryKeyCallBacks,
					       &kCFTypeDictionaryValueCallBacks);
	rc = send_props(s, d);
	CFRelease(d);
	CFRelease(req);
	if (vPmk != NULL)
		CFRelease(vPmk);
	if (vBssid != NULL)
		CFRelease(vBssid);
	CFRelease(vSsid);
	if (rc != 0)
		return rc;

	printf("Connecting to \"%s\"...\n", ssid);
	sleep(1);
	for (int i = 0; i < 90; i++) {
		long st = get_num(s, "RTL Link State");

		if (st == 6 || st == 7 || st == 8)	/* connected, failed, disconnected */
			break;
		sleep(1);
	}
	print_status(s);
	return get_num(s, "RTL Link State") == 6 ? 0 : 2;
}

static int cmd_disconnect(io_service_t s)
{
	const void *k[] = { CFSTR("RTL Disconnect") };
	const void *v[] = { kCFBooleanTrue };
	CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 1,
					       &kCFTypeDictionaryKeyCallBacks,
					       &kCFTypeDictionaryValueCallBacks);
	int rc = send_props(s, d);

	CFRelease(d);
	if (rc == 0) {
		sleep(2);
		print_status(s);
	}
	return rc;
}

static int cmd_scan(io_service_t s)
{
	CFTypeRef v;
	char line[256];

	/* New scan (admin; also works while connected), then the list. */
	const void *k[] = { CFSTR("RTL Scan") };
	const void *val[] = { kCFBooleanTrue };
	CFDictionaryRef d = CFDictionaryCreate(NULL, k, val, 1,
					       &kCFTypeDictionaryKeyCallBacks,
					       &kCFTypeDictionaryValueCallBacks);
	if (IORegistryEntrySetCFProperties(s, d) == KERN_SUCCESS) {
		bool started = false;

		printf("Searching...\n");
		for (int i = 0; i < 300; i++) {
			long st = get_num(s, "RTL Scan State");
			if (st == 1 || st == 2)
				started = true;
			else if ((st == 3 || st == 4) && (started || i >= 20))
				break;
			usleep(100000);
		}
	} else {
		fprintf(stderr, "Could not start a new search (administrator only): last results.\n");
	}
	CFRelease(d);

	v = IORegistryEntryCreateCFProperty(s, CFSTR("RTL Networks"), NULL, 0);

	if (v == NULL || CFGetTypeID(v) != CFArrayGetTypeID()) {
		fprintf(stderr, "No scan results.\n");
		if (v != NULL)
			CFRelease(v);
		return 1;
	}
	for (CFIndex i = 0; i < CFArrayGetCount(v); i++) {
		CFStringRef str = CFArrayGetValueAtIndex(v, i);
		if (CFStringGetCString(str, line, sizeof(line), kCFStringEncodingUTF8))
			printf("%s\n", line);
	}
	CFRelease(v);
	return 0;
}

static int cmd_country(io_service_t s, const char *cc)
{
	if (strlen(cc) != 2) {
		fprintf(stderr, "Country: two letters, e.g. FR.\n");
		return 1;
	}
	CFStringRef v = CFStringCreateWithCString(NULL, cc, kCFStringEncodingASCII);
	const void *k[] = { CFSTR("RTL Country") };
	const void *val[] = { v };
	CFDictionaryRef d = CFDictionaryCreate(NULL, k, val, 1,
					       &kCFTypeDictionaryKeyCallBacks,
					       &kCFTypeDictionaryValueCallBacks);
	int rc = send_props(s, d);
	CFRelease(d);
	CFRelease(v);
	if (rc == 0)
		printf("Country set to %s.\n", cc);
	return rc;
}

static void usage(void)
{
	fprintf(stderr,
		"Usage:\n"
		"  sudo rtlctl connect \"Network name\"\n"
		"  pbpaste | sudo rtlctl connect \"Network name\" -\n"
		"  sudo rtlctl connect \"Network name\" --open   (no password)\n"
		"  sudo rtlctl disconnect\n"
		"  sudo rtlctl country FR\n"
		"  sudo rtlctl connect \"Network name\" --bssid aa:bb:cc:dd:ee:ff\n"
		"  sudo rtlctl ax on|off\n"
		"  rtlctl status\n"
		"  rtlctl scan\n");
}

int main(int argc, char **argv)
{
	io_service_t s;
	int rc;

	if (argc < 2) {
		usage();
		return 1;
	}
	s = find_kext();
	if (s == IO_OBJECT_NULL)
		return 1;

	if (strcmp(argv[1], "connect") == 0 && argc >= 3) {
		int mode = 0;
		const char *bssid = NULL;
		rc = 0;
		for (int i = 3; i < argc; i++) {
			if (strcmp(argv[i], "-") == 0)
				mode = 1;
			else if (strcmp(argv[i], "--open") == 0)
				mode = 2;
			else if (strcmp(argv[i], "--bssid") == 0 && i + 1 < argc)
				bssid = argv[++i];
			else
				rc = -1;
		}
		if (rc == -1) {
			usage();
			rc = 1;
		} else {
			rc = cmd_connect(s, argv[2], mode, bssid);
		}
	} else if (strcmp(argv[1], "ax") == 0 && argc == 3 &&
		   (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
		const void *k[] = { CFSTR("RTL 802.11ax") };
		const void *v[] = { strcmp(argv[2], "on") == 0 ? kCFBooleanTrue
							       : kCFBooleanFalse };
		CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 1,
						       &kCFTypeDictionaryKeyCallBacks,
						       &kCFTypeDictionaryValueCallBacks);
		rc = send_props(s, d);
		CFRelease(d);
		if (rc == 0)
			printf("802.11ax %s (from the next connection on).\n", argv[2]);
	}
	else if (strcmp(argv[1], "country") == 0 && argc == 3)
		rc = cmd_country(s, argv[2]);
	else if (strcmp(argv[1], "disconnect") == 0)
		rc = cmd_disconnect(s);
	else if (strcmp(argv[1], "status") == 0) {
		print_status(s);
		rc = 0;
	} else if (strcmp(argv[1], "scan") == 0)
		rc = cmd_scan(s);
	else {
		usage();
		rc = 1;
	}
	IOObjectRelease(s);
	return rc;
}
