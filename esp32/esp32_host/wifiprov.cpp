// WiFi provisioning.  See wifiprov.h for why there are no compile-time
// credentials.

#include "wifiprov.h"

// For USBSerial.  NOT optional, and NOT to be answered by taking the
// compiler's suggestion: without this include, g++ reports
// "'USBSerial' was not declared in this scope; did you mean 'Serial'?" - and
// on this board Serial is the UART to the RA4M1.  Accepting that suggestion
// would send every WiFi diagnostic onto the inter-processor link as a
// malformed command, where it is invisible to a person and noise to the slave.
#include <esp_uno_r4.h>

#include <Preferences.h>
#include <WiFi.h>
#include <esp_mac.h>       // esp_read_mac(), ESP_MAC_WIFI_STA
#include <esp_wifi.h>

#include "api_token.h"
#include "hwtoken.h"
#include "link.h"

#ifndef CT_HOSTNAME
#define CT_HOSTNAME "curvetracer"
#endif

#define NVS_NS     "ctrace"
#define NVS_SSID   "wifi_ssid"
#define NVS_PASS   "wifi_pass"

static Preferences gPrefs;

static char gSsid[33];
static char gPass[65];
static char gApSsid[33];
static char gApPass[16];
static char gIp[20];

static bool     gApUp      = false;
static bool     gStaUp     = false;
static uint32_t gStaTryMs  = 0;
static uint32_t gStartMs   = 0;
static bool     gWaiting   = false;

/* ------------------------------------------------------------- derived --- */

// The AP passphrase: twelve lowercase hex digits of the API token digest.
//
// DERIVED, NOT STORED, so there is no third secret to generate, keep or lose,
// and tools/mkapitoken.py prints the same string because it derives it the
// same way from the same bytes.  Twelve hex characters is 48 bits, which is
// far past what a passerby will guess and comfortably inside WPA2's 8..63
// character range.
//
// This is not protecting the instrument - the provisioning POST is token-gated
// separately.  It is protecting the OPERATOR'S OWN network passphrase, which
// they are about to type into a form that would otherwise cross an open link.
static void deriveAp(void) {
  static const char kHex[] = "0123456789abcdef";
  for (int i = 0; i < 6; i++) {
    gApPass[i * 2]     = kHex[(API_TOKEN_SHA256[i] >> 4) & 0xF];
    gApPass[i * 2 + 1] = kHex[API_TOKEN_SHA256[i] & 0xF];
  }
  gApPass[12] = '\0';

  // esp_read_mac(), NOT WiFi.macAddress(), AND THIS IS THE SECOND ATTEMPT.
  //
  // WiFi.macAddress() asks the WiFi driver, and before the interface is
  // actually running it answers with six zero bytes.  The first fix for that
  // was to call WiFi.mode(WIFI_STA) beforehand to start the driver - and it
  // DID NOT WORK: the board came up advertising curvetracer-000000, because
  // setting the mode does not get the station interface far enough along for
  // the driver to have a MAC to report.
  //
  // esp_read_mac() reads the eFuse directly.  It needs no driver, no mode and
  // no ordering, so there is no state in which it can return zeros - which
  // makes it correct rather than merely earlier.  The lesson worth keeping is
  // that the first fix treated the symptom's trigger (driver not started)
  // instead of its cause (asking the wrong source).
  uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(gApSsid, sizeof(gApSsid), "%s-%02x%02x%02x",
           CT_HOSTNAME, mac[3], mac[4], mac[5]);
}

/* --------------------------------------------------------------- state --- */

static void loadCreds(void) {
  gPrefs.begin(NVS_NS, true);
  String s = gPrefs.getString(NVS_SSID, "");
  String p = gPrefs.getString(NVS_PASS, "");
  gPrefs.end();
  snprintf(gSsid, sizeof(gSsid), "%s", s.c_str());
  snprintf(gPass, sizeof(gPass), "%s", p.c_str());
}

static void startAp(void) {
  if (gApUp) return;
  // AP_STA, not AP: the station side must keep trying while the AP is up, or
  // a board whose network was briefly down would sit in its recovery state
  // for ever and have to be provisioned again to do nothing.
  WiFi.mode(gSsid[0] ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(gApSsid, gApPass);
  gApUp = true;
  USBSerial.print("[wifi] AP up: ");
  USBSerial.print(gApSsid);
  USBSerial.print("  pass ");
  USBSerial.print(gApPass);
  USBSerial.print("  http://");
  USBSerial.println(WiFi.softAPIP());
}

static void startSta(void) {
  if (!gSsid[0]) return;
  WiFi.mode(gApUp ? WIFI_AP_STA : WIFI_STA);
  WiFi.setHostname(CT_HOSTNAME);
  WiFi.setSleep(false);          // a sleeping radio adds seconds to a poll
  WiFi.begin(gSsid, gPass);
  gStaTryMs = millis();
  gWaiting = true;
  USBSerial.print("[wifi] joining ");
  USBSerial.println(gSsid);
}

void wifipBegin(void) {
  gStartMs = millis();
  gIp[0] = '\0';
  loadCreds();

  // START THE DRIVER BEFORE READING THE MAC.  WiFi.macAddress() returns all
  // zeros until the WiFi driver is up - hwtoken.h carries an explicit guard
  // for that case, so it has been met on this bench before.  The AP's name is
  // derived from the MAC's last three octets, so a zero MAC would advertise
  // curvetracer-000000 while tools/mkapitoken.py predicted the real name, and
  // the operator would be looking for a network that is not there.
  //
  // Setting the mode is what starts it; which mode does not matter, because
  // the branch below sets the one it actually wants.
  WiFi.mode(WIFI_STA);
  deriveAp();

  USBSerial.print("[wifi] stored ssid: ");
  USBSerial.println(gSsid[0] ? gSsid : "(none)");

  if (!gSsid[0]) {
    // NO CREDENTIALS: this is the provisioning state and it is permanent until
    // somebody provides some.  It does not time out and does not fall back to
    // anything, because there is nothing to fall back to - a board that went
    // quiet here would be unreachable by any route but the jumper.
    startAp();
    return;
  }
  startSta();
}

void wifipService(void) {
  const bool up = (WiFi.status() == WL_CONNECTED);

  if (up && !gStaUp) {
    gStaUp = true;
    gWaiting = false;
    snprintf(gIp, sizeof(gIp), "%s", WiFi.localIP().toString().c_str());
    USBSerial.print("[wifi] joined, ");
    USBSerial.println(gIp);

    // Drop the AP once the station is up.  Leaving it running would keep a
    // second network advertised for ever and halve the radio's time on the
    // one that matters.
    if (gApUp) {
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      gApUp = false;
      USBSerial.println("[wifi] AP down, station is up");
    }
    return;
  }

  if (!up && gStaUp) {
    gStaUp = false;
    gIp[0] = '\0';
    gStaTryMs = millis();
    gWaiting = true;
    USBSerial.println("[wifi] station dropped");
  }

  if (up) return;

  // Not connected.  Once the initial grace period has elapsed, raise the AP
  // so there is always a way in, then keep retrying the station side.
  if (gWaiting && (uint32_t)(millis() - gStaTryMs) >= WIFIP_STA_WAIT_MS) {
    gWaiting = false;
    USBSerial.println("[wifi] no association; raising the AP and "
                      "retrying in the background");
    startAp();
  }

  if (!gWaiting && gSsid[0] &&
      (uint32_t)(millis() - gStaTryMs) >= WIFIP_RETRY_MS) {
    gStaTryMs = millis();
    WiFi.begin(gSsid, gPass);
  }
}

bool wifipStaConnected(void)   { return gStaUp; }
bool wifipApUp(void)           { return gApUp; }
bool wifipHaveCredentials(void){ return gSsid[0] != '\0'; }
const char *wifipApSsid(void)  { return gApSsid; }
const char *wifipApPass(void)  { return gApPass; }
const char *wifipStoredSsid(void) { return gSsid; }
const char *wifipIp(void)      { return gIp; }

bool wifipProvisioning(void) {
  // Provisioning means "no working station connection", not "no credentials".
  // Somebody who has joined this board's own access point is there to fix the
  // network, whichever of the two reasons brought the AP up.
  return gApUp && !gStaUp;
}

/* -------------------------------------------------------------- routes --- */

void wifipRoutes(WebServer &server) {
  WebServer *srv = &server;

  server.on("/api/wifi", HTTP_GET, [srv]() {
    uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
    WiFi.macAddress(mac);
    char b[384];
    // THE STORED PASSPHRASE IS NEVER IN THIS RESPONSE, and neither is the AP's.
    // The operator's network passphrase is their secret, not the instrument's
    // to hand back to anything that can reach port 80; and an endpoint that
    // echoes a credential is one screenshot away from publishing it.
    const int n = snprintf(b, sizeof(b),
      "{\"sta_connected\":%s,\"ap_up\":%s,\"provisioning\":%s,"
      "\"ssid\":\"%s\",\"ip\":\"%s\",\"ap_ssid\":\"%s\","
      "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"rssi\":%d}",
      gStaUp ? "true" : "false", gApUp ? "true" : "false",
      wifipProvisioning() ? "true" : "false",
      gSsid, gIp, gApSsid,
      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
      gStaUp ? WiFi.RSSI() : 0);
    if (n <= 0 || n >= (int)sizeof(b)) {
      srv->send(500, "application/json", "{\"err\":\"truncated\"}");
      return;
    }
    srv->send(200, "application/json", b);
  });

  server.on("/api/wifi", HTTP_POST, [srv]() {
    // Token-gated even on the provisioning AP.  Reaching the access point is
    // not authority to reconfigure the instrument, and the token is something
    // the operator already has.
    if (!srv->hasArg("token") || !hwTokenOk(srv->arg("token"))) {
      srv->send(403, "application/json", "{\"err\":\"token\"}");
      return;
    }
    if (!srv->hasArg("ssid")) {
      srv->send(400, "application/json", "{\"err\":\"ssid required\"}");
      return;
    }
    String s = srv->arg("ssid");
    String p = srv->hasArg("pass") ? srv->arg("pass") : String("");
    if (s.length() == 0 || s.length() > 32 || p.length() > 64) {
      srv->send(400, "application/json",
                "{\"err\":\"ssid 1..32 and pass 0..64 characters\"}");
      return;
    }

    gPrefs.begin(NVS_NS, false);
    gPrefs.putString(NVS_SSID, s);
    gPrefs.putString(NVS_PASS, p);
    gPrefs.end();

    // Answer BEFORE rebooting, and reboot rather than reconnecting in place.
    // A reconnect from inside a request handler tears down the socket the
    // answer is traveling on, so the operator sees a failed request after a
    // successful save - which reads as "it did not work" and invites a second
    // attempt.  The reply goes out, then the board restarts and takes the
    // ordinary boot path, which is the one that has been tested.
    srv->send(200, "application/json",
              "{\"saved\":true,\"note\":\"rebooting to join; if it cannot "
              "associate the access point comes back automatically\"}");
    // Outputs down first: a reboot with a bias applied leaves the DUT driven
    // across the restart with nothing watching it.
    linkSafeAll();
    delay(250);
    ESP.restart();
  });

  server.on("/api/wifi/forget", HTTP_POST, [srv]() {
    if (!srv->hasArg("token") || !hwTokenOk(srv->arg("token"))) {
      srv->send(403, "application/json", "{\"err\":\"token\"}");
      return;
    }
    gPrefs.begin(NVS_NS, false);
    gPrefs.remove(NVS_SSID);
    gPrefs.remove(NVS_PASS);
    gPrefs.end();
    srv->send(200, "application/json",
              "{\"forgotten\":true,\"note\":\"rebooting into the access "
              "point\"}");
    linkSafeAll();
    delay(250);
    ESP.restart();
  });
}
