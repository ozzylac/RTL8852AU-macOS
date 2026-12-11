//
//  rtlctl.c
//  RTL8852AU-macOS
//
//  Pilote le kext depuis le Terminal :
//
//    sudo rtlctl connect "Nom du réseau"   (demande le mot de passe)
//    pbpaste | sudo rtlctl connect "Nom du réseau" -   (presse-papiers)
//    sudo rtlctl disconnect
//    rtlctl status
//    rtlctl scan                            (réseaux vus au dernier scan)
//
//  Le mot de passe ne quitte pas ce programme : on calcule ici la clé
//  WPA2 (PMK = PBKDF2-SHA1(mot de passe, SSID, 4096 tours, 32 octets)) et
//  seule cette clé est transmise au kext.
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
		fprintf(stderr, "Kext RTL8852AU introuvable (clé branchée ? CD « TP-Link » éjecté ?)\n");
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

	printf("État        : %s\n", state[0] ? state : "?");
	if (ssid[0])
		printf("Réseau      : %s (%s, canal %ld)\n", ssid, bssid,
		       get_num(s, "RTL Link Channel"));
	if (get_num(s, "RTL Link Error") > 0)
		printf("Erreur      : %s (code %ld)\n", err,
		       get_num(s, "RTL Link Status Code"));
	if (get_num(s, "RTL Link AID") > 0)
		printf("AID         : %ld\n", get_num(s, "RTL Link AID"));
	printf("Trames      : %ld envoyées, %ld EAPOL reçues, %ld données reçues "
	       "dont %ld déchiffrées\n",
	       get_num(s, "RTL Link TX Frames"), get_num(s, "RTL Link EAPOL RX"),
	       get_num(s, "RTL Link RX Data"), get_num(s, "RTL Link RX Decrypted"));

	char bsd[32];
	if (get_str(s, "RTL BSD Name", bsd, sizeof(bsd)))
		printf("Interface   : %s (%s)\n", bsd,
		       get_num(s, "RTL Net Enabled") == 1 ? "active" : "inactive");
	printf("Données     : %ld envoyées (%ld jetées), %ld reçues (%ld jetées), "
	       "%ld renouvellements de clé de groupe\n",
	       get_num(s, "RTL Data TX"), get_num(s, "RTL Data TX Dropped"),
	       get_num(s, "RTL Data RX"), get_num(s, "RTL Data RX Dropped"),
	       get_num(s, "RTL GTK Rekeys"));
}

static int send_props(io_service_t s, CFDictionaryRef d)
{
	kern_return_t kr = IORegistryEntrySetCFProperties(s, d);

	if (kr == kIOReturnNotPrivileged) {
		fprintf(stderr, "Il faut être root : relance avec sudo.\n");
		return 1;
	}
	if (kr == kIOReturnNotReady) {
		fprintf(stderr, "La clé n'est pas encore prête, réessaie dans quelques secondes.\n");
		return 1;
	}
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "Erreur du kext : 0x%x\n", kr);
		return 1;
	}
	return 0;
}

static int cmd_connect(io_service_t s, const char *ssid, bool from_stdin)
{
	char pass[128];
	uint8_t pmk[32];
	size_t plen, slen = strlen(ssid);
	int rc;

	if (slen == 0 || slen > 32) {
		fprintf(stderr, "Nom de réseau invalide (1 à 32 octets).\n");
		return 1;
	}
	if (from_stdin) {
		/* ex. : pbpaste | sudo rtlctl connect "SSID" - */
		if (fgets(pass, sizeof(pass), stdin) == NULL) {
			fprintf(stderr, "Aucun mot de passe sur l'entrée standard.\n");
			return 1;
		}
		pass[strcspn(pass, "\r\n")] = '\0';
	} else if (readpassphrase("Mot de passe Wi-Fi : ", pass, sizeof(pass),
				  RPP_REQUIRE_TTY) == NULL) {
		fprintf(stderr, "Lecture du mot de passe impossible.\n");
		return 1;
	}
	plen = strlen(pass);
	if (plen < 8 || plen > 63) {
		memset(pass, 0, sizeof(pass));
		fprintf(stderr, "Un mot de passe WPA2 fait de 8 à 63 caractères.\n");
		return 1;
	}

	CCKeyDerivationPBKDF(kCCPBKDF2, pass, plen, (const uint8_t *)ssid, slen,
			     kCCPRFHmacAlgSHA1, 4096, pmk, sizeof(pmk));
	memset(pass, 0, sizeof(pass));

	CFStringRef kSsid = CFSTR("SSID"), kPmk = CFSTR("PMK");
	CFStringRef vSsid = CFStringCreateWithBytes(NULL, (const UInt8 *)ssid,
						    (CFIndex)slen,
						    kCFStringEncodingUTF8, false);
	CFDataRef vPmk = CFDataCreate(NULL, pmk, sizeof(pmk));
	memset(pmk, 0, sizeof(pmk));
	if (vSsid == NULL || vPmk == NULL) {
		fprintf(stderr, "Nom de réseau non UTF-8.\n");
		return 1;
	}

	const void *rk[] = { kSsid, kPmk };
	const void *rv[] = { vSsid, vPmk };
	CFDictionaryRef req = CFDictionaryCreate(NULL, rk, rv, 2,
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
	CFRelease(vPmk);
	CFRelease(vSsid);
	if (rc != 0)
		return rc;

	printf("Connexion à « %s »...\n", ssid);
	sleep(1);
	for (int i = 0; i < 90; i++) {
		long st = get_num(s, "RTL Link State");

		if (st == 6 || st == 7 || st == 8)	/* connecté, échec, déconnecté */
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
	CFTypeRef v = IORegistryEntryCreateCFProperty(s, CFSTR("RTL Networks"), NULL, 0);
	char line[256];

	if (v == NULL || CFGetTypeID(v) != CFArrayGetTypeID()) {
		fprintf(stderr, "Aucun résultat de scan.\n");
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

static void usage(void)
{
	fprintf(stderr,
		"Usage :\n"
		"  sudo rtlctl connect \"Nom du réseau\"\n"
		"  pbpaste | sudo rtlctl connect \"Nom du réseau\" -\n"
		"  sudo rtlctl disconnect\n"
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

	if (strcmp(argv[1], "connect") == 0 && argc == 3)
		rc = cmd_connect(s, argv[2], false);
	else if (strcmp(argv[1], "connect") == 0 && argc == 4 &&
		 strcmp(argv[3], "-") == 0)
		rc = cmd_connect(s, argv[2], true);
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
