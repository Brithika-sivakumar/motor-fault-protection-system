/*
 * secrets.example.h - template for your private settings.
 *
 * 1. Copy this file to "secrets.h" in the same folder.
 * 2. Fill in your values.
 * secrets.h is listed in .gitignore, so your keys are never committed.
 */
#pragma once

// Wi-Fi
static const char *WIFI_SSID     = "YOUR_WIFI_SSID";
static const char *WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";

// ThingSpeak channel -> API Keys -> "Write API Key"
static const char *TS_WRITE_API_KEY  = "YOUR_CHANNEL_WRITE_API_KEY";

// ThingSpeak -> Account -> My Profile -> "Alerts API Key" (starts with TAK).
// Alert emails are delivered to the e-mail address of the ThingSpeak account.
static const char *TS_ALERTS_API_KEY = "YOUR_ALERTS_API_KEY";
