#include "lcd/chat_store.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace Orchid {

const char* const REACTIONS[6] = {"👍", "❤️", "😂", "👋", "❗", "❓"};

namespace {
constexpr size_t MAX_CHATS = 32;
constexpr uint32_t INDEX_MAGIC = 0x3143484D; // "MHC1"

struct IndexEntry {
    uint32_t key;
    uint32_t firstUnread;
    uint16_t unread;
    uint8_t channel;
    uint8_t reserved;
    char name[32];
    char tag[8];
};

class Guard {
public:
    explicit Guard(ChatStore::FileLock* lock) : _lock(lock) { if (_lock) _lock->lock(); }
    ~Guard() { if (_lock) _lock->unlock(); }
private:
    ChatStore::FileLock* _lock;
};

uint32_t fileRecords(const char* path) {
    struct stat st;
    return stat(path, &st) ? 0 : st.st_size / sizeof(Message);
}
} // namespace

void copyUtf8(char* to, size_t size, const char* from) {
    size_t n = strlen(from);
    if (n >= size) {
        n = size - 1;
        while (n && ((uint8_t)from[n] & 0xC0) == 0x80) --n;
    }
    memmove(to, from, n);
    to[n] = '\0';
}

uint32_t channelKey(const Core::Channel& channel) {
    uint32_t hash = 2166136261u;
    auto add = [&](uint8_t b) { hash = (hash ^ b) * 16777619u; };
    for (const char* p = channel.label; *p; ++p) add(*p);
    add(0);
    for (size_t i = 0; i < channel.pskLen; ++i) add(channel.psk[i]);
    return hash;
}

bool ChatStore::open(const std::string& folder, uint32_t maxMessages, FileLock* lock) {
    _lock = lock;
    _maxMessages = maxMessages;
    _chats.clear();
    {
        Guard guard(_lock);
        mkdir(folder.c_str(), 0755);
        struct stat st;
        if (stat(folder.c_str(), &st)) return false;
        _folder = folder;

        // The old index is only removed once the new one is complete.
        FILE* f = fopen((_folder + "/index").c_str(), "rb");
        if (!f) f = fopen((_folder + "/index.new").c_str(), "rb");
        if (f) {
            uint32_t magic = 0;
            IndexEntry e;
            if (fread(&magic, sizeof(magic), 1, f) == 1 && magic == INDEX_MAGIC) {
                while (_chats.size() < MAX_CHATS && fread(&e, sizeof(e), 1, f) == 1) {
                    Chat chat = {};
                    chat.key = e.key;
                    chat.channel = e.channel;
                    chat.slot = -1;
                    chat.unread = e.unread;
                    chat.firstUnread = e.firstUnread;
                    memcpy(chat.name, e.name, sizeof(chat.name));
                    memcpy(chat.tag, e.tag, sizeof(chat.tag));
                    chat.name[sizeof(chat.name) - 1] = chat.tag[sizeof(chat.tag) - 1] = '\0';
                    _chats.push_back(chat);
                }
            }
            fclose(f);
        }
    }
    for (auto& chat : _chats) loadTail(chat);
    sort();
    ++_generation;
    return true;
}

std::string ChatStore::path(const Chat& chat) const {
    char name[24];
    snprintf(name, sizeof(name), "/%c%08x.msg", chat.channel ? 'c' : 'd', (unsigned)chat.key);
    return _folder + name;
}

void ChatStore::loadTail(Chat& chat) {
    if (!isOpen()) return;
    {
        Guard guard(_lock);
        chat.count = fileRecords(path(chat).c_str());
    }
    if (chat.unread > chat.count) chat.unread = chat.count;
    if (!chat.count) return;
    if (const Message* last = message(chat, chat.count - 1)) describe(chat, *last);
}

void ChatStore::describe(Chat& chat, const Message& m) {
    chat.time = m.time;
    std::string text;
    if (chat.channel && !m.outgoing()) text = std::string(m.tag) + ": ";
    else if (m.outgoing()) text = "You: ";
    text += m.text;
    std::replace(text.begin(), text.end(), '\n', ' ');
    copyUtf8(chat.preview, sizeof(chat.preview), text.c_str());
}

void ChatStore::setChannels(const Core::Settings& settings) {
    bool changed = false;
    std::vector<uint32_t> keep;
    for (size_t i = 0; i < Core::MAX_CHANNELS; ++i) {
        const auto& channel = settings.channels[i];
        if (!channel.enabled) continue;
        const uint32_t key = channelKey(channel);
        keep.push_back(key);
        Chat* chat = find(key, true);
        if (!chat) {
            Chat fresh = {};
            fresh.key = key;
            fresh.channel = true;
            _chats.push_back(fresh);
            chat = &_chats.back();
            chat->slot = -1;
            copyUtf8(chat->name, sizeof(chat->name), channel.label);
            loadTail(*chat);
        }
        if (chat->slot != (int8_t)i) {
            chat->slot = i;
            changed = true;
        }
    }
    for (auto& chat : _chats) {
        if (chat.channel && chat.slot >= 0 && std::find(keep.begin(), keep.end(), chat.key) == keep.end()) {
            chat.slot = -1; // its messages stay readable
            changed = true;
        }
    }
    // A removed channel that never held anything has nothing to show.
    const size_t before = _chats.size();
    _chats.erase(std::remove_if(_chats.begin(), _chats.end(),
        [](const Chat& c) { return c.channel && c.slot < 0 && !c.count; }), _chats.end());
    if (!changed && before == _chats.size()) return;
    sort();
    saveIndex();
    ++_generation;
}

Chat* ChatStore::find(uint32_t key, bool channel) {
    for (auto& chat : _chats)
        if (chat.key == key && chat.channel == channel) return &chat;
    return nullptr;
}

Chat* ChatStore::channelBySlot(uint8_t slot) {
    for (auto& chat : _chats)
        if (chat.channel && chat.slot == slot) return &chat;
    return nullptr;
}

Chat& ChatStore::person(uint32_t node, const char* longName, const char* shortName) {
    Chat* chat = find(node, false);
    if (!chat) {
        if (_chats.size() >= MAX_CHATS) {
            // Leave out the quietest person. Their file stays and is found again when they write.
            for (size_t i = _chats.size(); i-- > 0;)
                if (!_chats[i].channel) { _chats.erase(_chats.begin() + i); break; }
        }
        Chat fresh = {};
        fresh.key = node;
        fresh.slot = -1;
        snprintf(fresh.tag, sizeof(fresh.tag), "%04x", (unsigned)(node & 0xffff));
        snprintf(fresh.name, sizeof(fresh.name), "!%08x", (unsigned)node);
        _chats.push_back(fresh);
        chat = &_chats.back();
        loadTail(*chat);
        ++_generation;
    }
    if (longName && *longName) copyUtf8(chat->name, sizeof(chat->name), longName);
    if (shortName && *shortName) copyUtf8(chat->tag, sizeof(chat->tag), shortName);
    return *chat;
}

unsigned ChatStore::unread(bool channels, bool people) const {
    unsigned n = 0;
    for (const auto& chat : _chats)
        if (chat.channel ? channels : people) n += chat.unread;
    return n;
}

void ChatStore::sort() {
    std::stable_sort(_chats.begin(), _chats.end(), [](const Chat& a, const Chat& b) {
        if ((a.count != 0) != (b.count != 0)) return a.count != 0;
        if (a.time != b.time) return a.time > b.time;
        return a.channel && b.channel && a.slot < b.slot;
    });
}

Chat* ChatStore::received(const Core::Event& event, uint32_t self, uint32_t now) {
    const bool mine = event.from == self;
    const bool toAll = event.to == EVERYONE;
    Chat* chat;
    if (toAll) chat = channelBySlot(event.channel);
    else if (mine) chat = &person(event.to, event.peerLong, event.peerShort);
    else chat = &person(event.from, event.peerLong, event.peerShort);
    if (!chat) return nullptr;

    if (event.emoji) return react(*chat, event.replyTo, event.text) ? chat : nullptr;

    // Our own messages come back from the radio, and a message can arrive twice.
    for (uint32_t i = chat->count, seen = 0; i > 0 && seen < 6; ++seen) {
        const Message* old = message(*chat, --i);
        if (old && old->id == event.id && old->from == event.from) return nullptr;
    }

    Message m = {};
    m.mark = Message::MARK;
    m.delivery = mine ? Delivery::Sending : Delivery::Received; // mine: written in the phone app
    m.id = event.id;
    m.from = event.from;
    m.replyTo = event.replyTo;
    m.time = now;
    m.snr = (int8_t)event.snr;
    if (*event.peerShort) copyUtf8(m.tag, sizeof(m.tag), event.peerShort);
    else snprintf(m.tag, sizeof(m.tag), "%04x", (unsigned)(event.from & 0xffff));
    copyUtf8(m.text, sizeof(m.text), event.text);
    m.textLength = strlen(m.text);
    if (!mine) {
        if (!chat->unread) chat->firstUnread = chat->count;
        ++chat->unread;
    }
    const uint32_t key = chat->key;
    const bool channel = chat->channel;
    append(*chat, m);
    return find(key, channel);
}

Chat* ChatStore::sending(Chat& chat, uint32_t id, uint32_t self, const char* tag, const char* text, uint32_t replyTo, uint32_t now) {
    Message m = {};
    m.mark = Message::MARK;
    m.delivery = Delivery::Sending;
    m.id = id;
    m.from = self;
    m.replyTo = replyTo;
    m.time = now;
    copyUtf8(m.tag, sizeof(m.tag), tag);
    copyUtf8(m.text, sizeof(m.text), text);
    m.textLength = strlen(m.text);
    chat.unread = 0;
    const uint32_t key = chat.key;
    const bool channel = chat.channel;
    return append(chat, m) ? find(key, channel) : nullptr;
}

bool ChatStore::append(Chat& chat, const Message& m) {
    bool ok = false;
    if (isOpen()) {
        Guard guard(_lock);
        // A power cut can leave part of a record at the end: write over it.
        FILE* f = fopen(path(chat).c_str(), "r+b");
        if (!f) f = fopen(path(chat).c_str(), "w+b");
        if (f) {
            ok = !fseek(f, (long)(chat.count * sizeof(Message)), SEEK_SET) && fwrite(&m, sizeof(m), 1, f) == 1;
            ok = !fclose(f) && ok;
        }
    }
    if (ok) {
        if (m.outgoing()) {
            _pending[_nextPending] = {m.id, chat.key, chat.count, chat.channel};
            _nextPending = (_nextPending + 1) % 8;
        }
        ++chat.count;
    } else if (chat.unread && !m.outgoing()) {
        --chat.unread;
    }
    describe(chat, m);
    if (_maxMessages && chat.count > _maxMessages) trim(chat);
    // Moves chats: references are void from here on. The latest goes first even within one second.
    const size_t at = &chat - _chats.data();
    std::rotate(_chats.begin(), _chats.begin() + at, _chats.begin() + at + 1);
    sort();
    saveIndex();
    ++_generation;
    return ok;
}

void ChatStore::trim(Chat& chat) {
    const uint32_t drop = chat.count - _maxMessages / 2;
    const std::string from = path(chat), to = from + ".new";
    bool ok = true;
    {
        Guard guard(_lock);
        FILE* in = fopen(from.c_str(), "rb");
        FILE* out = fopen(to.c_str(), "wb");
        Message m;
        ok = in && out && !fseek(in, (long)(drop * sizeof(Message)), SEEK_SET);
        for (uint32_t i = drop; ok && i < chat.count; ++i)
            ok = fread(&m, sizeof(m), 1, in) == 1 && fwrite(&m, sizeof(m), 1, out) == 1;
        if (in) fclose(in);
        if (out) ok = !fclose(out) && ok;
        if (ok) {
            ::unlink(from.c_str());
            ok = !rename(to.c_str(), from.c_str());
        } else {
            ::unlink(to.c_str());
        }
    }
    if (!ok) return;
    forget(chat);
    chat.count -= drop;
    chat.firstUnread = chat.firstUnread > drop ? chat.firstUnread - drop : 0;
    for (auto& p : _pending) {
        if (p.key != chat.key || p.channel != chat.channel) continue;
        if (p.index < drop) p.id = 0;
        else p.index -= drop;
    }
}

const Message* ChatStore::message(const Chat& chat, uint32_t index) {
    if (index >= chat.count) return nullptr;
    Cached* oldest = &_cache[0];
    for (auto& c : _cache) {
        if (c.used && c.key == chat.key && c.channel == chat.channel && c.index == index) {
            c.used = ++_clock;
            return &c.message;
        }
        if (c.used < oldest->used) oldest = &c;
    }
    oldest->used = 0;
    bool ok = false;
    {
        Guard guard(_lock);
        if (FILE* f = fopen(path(chat).c_str(), "rb")) {
            ok = !fseek(f, (long)(index * sizeof(Message)), SEEK_SET) && fread(&oldest->message, sizeof(Message), 1, f) == 1;
            fclose(f);
        }
    }
    if (!ok || oldest->message.mark != Message::MARK) return nullptr;
    oldest->message.text[sizeof(oldest->message.text) - 1] = '\0';
    oldest->message.tag[sizeof(oldest->message.tag) - 1] = '\0';
    oldest->key = chat.key;
    oldest->channel = chat.channel;
    oldest->index = index;
    oldest->used = ++_clock;
    return &oldest->message;
}

bool ChatStore::update(const Chat& chat, uint32_t index, const Message& m) {
    bool ok = false;
    {
        Guard guard(_lock);
        if (FILE* f = fopen(path(chat).c_str(), "r+b")) {
            ok = !fseek(f, (long)(index * sizeof(Message)), SEEK_SET) && fwrite(&m, sizeof(m), 1, f) == 1;
            ok = !fclose(f) && ok;
        }
    }
    for (auto& c : _cache)
        if (c.used && c.key == chat.key && c.channel == chat.channel && c.index == index) c.message = m;
    ++_generation;
    return ok;
}

bool ChatStore::react(const Chat& chat, uint32_t id, const char* emoji) {
    uint8_t which = 0;
    for (uint8_t i = 0; i < 6; ++i)
        if (!strncmp(emoji, REACTIONS[i], (uint8_t)*REACTIONS[i] >= 0xF0 ? 4 : 3)) which = i + 1; // ignores variation marks
    if (!which) return false;
    for (uint32_t i = chat.count, seen = 0; i > 0 && seen < 50; ++seen) {
        const Message* old = message(chat, --i);
        if (!old || old->id != id) continue;
        Message m = *old;
        for (auto& slot : m.reactions) {
            if (slot == which) return false;
            if (slot) continue;
            slot = which;
            return update(chat, i, m);
        }
        return false;
    }
    return false;
}

bool ChatStore::delivery(const Core::Event& event) {
    for (auto& p : _pending) {
        if (!p.id || p.id != event.id) continue;
        const Chat* chat = find(p.key, p.channel);
        const Message* old = chat ? message(*chat, p.index) : nullptr;
        if (!old || old->id != event.id || old->delivery == Delivery::Confirmed) return false;
        Message m = *old;
        if (event.type == Core::EventType::Delivered)
            // For a direct message a neighbor relaying it is not delivery: only the person's own answer is.
            m.delivery = p.channel || event.from == p.key ? Delivery::Confirmed : Delivery::Sent;
        else
            // Nobody relayed a channel message: it was still sent, and nodes in range may have it.
            m.delivery = event.noReply && p.channel ? Delivery::Sent : Delivery::Failed;
        return m.delivery != old->delivery && update(*chat, p.index, m);
    }
    return false;
}

void ChatStore::markRead(Chat& chat) {
    if (!chat.unread) return;
    chat.unread = 0;
    saveIndex();
    ++_generation;
}

void ChatStore::forget(const Chat& chat) {
    for (auto& c : _cache)
        if (c.key == chat.key && c.channel == chat.channel) c.used = 0;
}

void ChatStore::remove(Chat& chat) {
    forget(chat);
    for (auto& p : _pending)
        if (p.key == chat.key && p.channel == chat.channel) p.id = 0;
    if (isOpen()) {
        Guard guard(_lock);
        ::unlink(path(chat).c_str());
    }
    if (chat.channel && chat.slot >= 0) {
        chat.count = chat.unread = chat.time = 0;
        chat.preview[0] = '\0';
    } else {
        _chats.erase(_chats.begin() + (&chat - _chats.data()));
    }
    sort();
    saveIndex();
    ++_generation;
}

void ChatStore::saveIndex() {
    if (!isOpen()) return;
    Guard guard(_lock);
    const std::string file = _folder + "/index", fresh = file + ".new";
    FILE* f = fopen(fresh.c_str(), "wb");
    if (!f) return;
    bool ok = fwrite(&INDEX_MAGIC, sizeof(INDEX_MAGIC), 1, f) == 1;
    for (const auto& chat : _chats) {
        IndexEntry e = {};
        e.key = chat.key;
        e.firstUnread = chat.firstUnread;
        e.unread = chat.unread;
        e.channel = chat.channel;
        memcpy(e.name, chat.name, sizeof(e.name));
        memcpy(e.tag, chat.tag, sizeof(e.tag));
        ok = ok && fwrite(&e, sizeof(e), 1, f) == 1;
    }
    if (fclose(f) || !ok) return;
    ::unlink(file.c_str());
    rename(fresh.c_str(), file.c_str());
}

} // namespace Orchid
