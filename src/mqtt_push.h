#pragma once
#include "eventlog.h"

// Push-only MQTT: events and state are published, no commands are accepted over MQTT.
void mqttBegin();
void mqttLoop();
void mqttPublishEvent(const LogRec& r, bool stored);
bool mqttConnected();
