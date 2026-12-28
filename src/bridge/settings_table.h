#pragma once
// Bridge only. Every detailed setting on one line: menus on all devices, for this node and for others, come from here.
#include "bridge/core.h"
#include "mesh/generated/meshtastic/admin.pb.h"

namespace Orchid::Core::Table {

struct Data { // one section, as the official code stores it
    meshtastic_Config config;
    meshtastic_ModuleConfig module;
};

struct Entry {
    Field field;
    uint8_t section;
    int32_t (*get)(const Data&);
    void (*set)(Data&, int32_t);
    char* (*text)(Data&); // for Text
};

const Entry* entry(uint8_t section, uint8_t index); // null past the end
bool isModule(uint8_t section);
uint32_t requestType(uint8_t section);               // ConfigType or ModuleConfigType
void fromOwn(uint8_t section, Data& out);
bool fromAnswer(uint8_t section, const meshtastic_AdminMessage& answer, Data& out);
void toChange(uint8_t section, const Data& data, meshtastic_AdminMessage& out);
void show(const Entry& entry, const Data& data, FieldValue& out);
bool store(const Entry& entry, const FieldValue& value, Data& data); // false when the value makes no sense

} // namespace Orchid::Core::Table
