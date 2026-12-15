#pragma once
#include <stdint.h>
enum EventCat : uint8_t { CAT_ALARM = 0, CAT_ARM = 1, CAT_ZONE = 2, CAT_TROUBLE = 3, CAT_SYSTEM = 4, CAT_WEB = 5 };
struct EventDef { uint8_t major; int16_t minor; uint8_t cat; uint8_t level; const char* msg; };
const EventDef* eventLookup(uint8_t major, uint8_t minor);
