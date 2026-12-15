#pragma once
#include <Arduino.h>

// On-board SSD1306 OLED: rotating status pages, alarm override, setup code on first run.
void displayBegin();
void displayLoop();
void displayMessage(const String& line1, const String& line2, uint32_t ms);  // temporary full-screen message
