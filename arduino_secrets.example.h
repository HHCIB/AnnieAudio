// Template for arduino_secrets.h. Copy this file to arduino_secrets.h and fill
// in your own values. arduino_secrets.h is in .gitignore; this file is not, so
// never put real values here.
#pragma once

// Home Wi-Fi used by "Add books over Wi-Fi" when the TF card has no wifi.txt.
// Leave both empty to rely on wifi.txt / the player's own network only.
#define SECRET_HOME_SSID ""
#define SECRET_HOME_PASSWORD ""

// The player's own network, used when there is no home Wi-Fi or it can't join.
#define SECRET_AP_SSID "AnnieAudio"
#define SECRET_AP_PASSWORD "change-me-please"   // at least 8 characters

// Name on the home network: http://<name>.local
#define SECRET_MDNS_NAME "annie"
