#pragma once
// Conversations kept in files, with only a small index in memory.
//
// Every conversation is one file of fixed-size records, so any message can be read or updated in
// place. Plain stdio, no Arduino: the same code runs in the tests on a computer.
#include "bridge/core.h"
#include <string>
#include <vector>

namespace Orchid {

constexpr uint32_t EVERYONE = 0xFFFFFFFF;

enum class Delivery : uint8_t { Received, Sending, Sent, Confirmed, Failed };

struct Message {
    uint8_t mark;       // MARK: tells a record from a hole left by a power cut
    Delivery delivery;
    uint8_t reactions[4]; // index into REACTIONS plus one, 0 = none
    uint8_t textLength;
    int8_t snr;
    uint32_t id;
    uint32_t from;
    uint32_t replyTo;
    uint32_t time;      // UTC, 0 = unknown
    char tag[8];        // sender's short name when it was sent
    char text[224];

    static constexpr uint8_t MARK = 0xA7;
    bool outgoing() const { return delivery != Delivery::Received; }
};
static_assert(sizeof(Message) == 256);

struct Chat {
    uint32_t key;      // node number, or a hash of the channel's name and key
    bool channel;
    int8_t slot;       // channel index in the radio settings, -1 when the channel no longer exists
    uint16_t unread;
    uint32_t firstUnread;
    uint32_t count;
    uint32_t time;     // of the last message
    char name[32];
    char tag[8];
    char preview[52];  // "TAG: text" in channels
};

extern const char* const REACTIONS[6];

class ChatStore {
public:
    // Files are only touched between these two, because the card shares its wires with the radio.
    struct FileLock { virtual void lock() = 0; virtual void unlock() = 0; };

    bool open(const std::string& folder, uint32_t maxMessages, FileLock* lock = nullptr);
    bool isOpen() const { return !_folder.empty(); }

    void setChannels(const Core::Settings& settings);
    const std::vector<Chat>& chats() const { return _chats; } // most recent first
    Chat* find(uint32_t key, bool channel);
    Chat* channelBySlot(uint8_t slot);
    Chat& person(uint32_t node, const char* longName, const char* shortName); // creates it
    unsigned unread(bool channels, bool people) const;

    // Both return the conversation, or null when there was nothing to add.
    Chat* received(const Core::Event& event, uint32_t self, uint32_t now);
    Chat* sending(Chat& chat, uint32_t id, uint32_t self, const char* tag, const char* text, uint32_t replyTo, uint32_t now);
    bool delivery(const Core::Event& event); // true when a message changed
    bool react(const Chat& chat, uint32_t id, const char* emoji); // likewise

    // Valid until a few other messages have been read. Null when it cannot be read.
    const Message* message(const Chat& chat, uint32_t index);
    void markRead(Chat& chat);
    void remove(Chat& chat); // the conversation and its messages

    uint32_t generation() const { return _generation; } // changes with every visible change

private:
    struct Cached { uint32_t key = 0, index = 0, used = 0; bool channel = false; Message message; };
    struct Pending { uint32_t id = 0, key = 0, index = 0; bool channel = false; };

    std::string path(const Chat& chat) const;
    bool append(Chat& chat, const Message& message);
    bool update(const Chat& chat, uint32_t index, const Message& message);
    void trim(Chat& chat);
    void describe(Chat& chat, const Message& message);
    void loadTail(Chat& chat);
    void saveIndex();
    void sort();
    void forget(const Chat& chat);

    std::string _folder;
    uint32_t _maxMessages = 0;
    FileLock* _lock = nullptr;
    std::vector<Chat> _chats;
    Cached _cache[8];
    Pending _pending[8];
    uint8_t _nextPending = 0;
    uint32_t _clock = 0;
    uint32_t _generation = 1;
};

uint32_t channelKey(const Core::Channel& channel);
// Cuts at a character boundary, so that a long UTF-8 text never ends in half a character.
void copyUtf8(char* to, size_t size, const char* from);

} // namespace Orchid
