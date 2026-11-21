/**************************************************************************
WiFi provisioning - credentials live in NVS, never in the image
SPDX-License-Identifier: MIT

THERE ARE NO COMPILE-TIME WIFI CREDENTIALS, and removing them is the point of
this file rather than a side effect.

The first image flashed onto this board carried placeholder credentials,
because the person flashing it had not supplied real ones.  That image could
not associate, so it could not be reached, so it could not be updated over the
air - and the only way in was the ESP32 download jumper, which needs hands on
the board.  A compile-time credential is therefore not merely inconvenient: it
makes the network reachable only to whoever can also rebuild and physically
reflash, which defeats the purpose of having OTA at all.

So:

  * credentials are stored in NVS and read at boot;
  * WITH NO CREDENTIALS the board brings up its own access point and serves a
    form.  That is the provisioning state and it does not time out, because a
    board that gave up and went quiet would be unreachable again;
  * WITH credentials it joins as a station, and IF THAT FAILS it raises the
    access point alongside and keeps retrying for ever.  A typo in a
    passphrase therefore costs a reconnection to the board's own AP, not a
    jumper visit;
  * changing networks later is the same form over the normal connection.

THE ACCESS POINT IS WPA2, AND ITS PASSPHRASE IS DERIVED FROM THE API TOKEN
DIGEST - the same bytes already compiled in as API_TOKEN_SHA256.  Two reasons
it is not simply an open network: the passphrase the operator types into the
form would otherwise cross an unencrypted link to anyone listening nearby, and
an open provisioning AP is a standing invitation to be reconfigured by a
passerby.  Deriving it from the digest means no new secret has to be stored,
generated or remembered, and tools/mkapitoken.py prints the same value because
it derives it the same way from the same bytes.

The POST that writes credentials is ALSO token-gated, so reaching the AP is not
by itself authority to reconfigure the instrument.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <WebServer.h>

// How long to wait for a station association before raising the AP beside it.
// Generous: a slow DHCP server or a busy channel should not push a working
// board into its recovery state.
#define WIFIP_STA_WAIT_MS   20000UL

// How often to retry the station connection while the AP is up.  Minutes, not
// seconds: each attempt disturbs the AP a listener may be using, and nothing
// here is urgent.
#define WIFIP_RETRY_MS      60000UL

void        wifipBegin(void);     // call once in setup(), after otaBegin()
void        wifipService(void);   // call every loop pass

bool        wifipStaConnected(void);
bool        wifipApUp(void);
bool        wifipHaveCredentials(void);

// The AP's own SSID and passphrase, both derived and both safe to display on
// the console of the board itself.  The passphrase is NOT served over HTTP.
const char *wifipApSsid(void);
const char *wifipApPass(void);

const char *wifipStoredSsid(void);   // "" when none; never the passphrase
const char *wifipIp(void);

// Registers /api/wifi (GET status, POST set) and /api/wifi/forget.
void        wifipRoutes(WebServer &server);

// True while the board is in its provisioning state, so the root route can
// serve the form instead of the instrument page.  Somebody who has just joined
// an access point called curvetracer-xxxxxx is there to provision it.
bool        wifipProvisioning(void);
