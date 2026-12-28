// Checks of src/lcd/chat_store.cpp on a computer. Usage: chat_store_test <empty folder>
#include "lcd/chat_store.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

using namespace Orchid;
constexpr uint32_t SELF = 0x100, MEI = 0x201, JO = 0x202;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

static Core::Event text(uint32_t id, uint32_t from, uint32_t to, const char* s, uint8_t channel = 0) {
    Core::Event e = {};
    e.type = Core::EventType::Text;
    e.id = id; e.from = from; e.to = to; e.channel = channel;
    copyUtf8(e.text, sizeof(e.text), s);
    if (from == MEI || to == MEI) { strcpy(e.peerShort, "MEI"); strcpy(e.peerLong, "Mei"); }
    return e;
}
static Core::Event answer(uint32_t id, uint32_t from, bool ok, bool noReply = false) {
    Core::Event e = {};
    e.type = ok ? Core::EventType::Delivered : Core::EventType::Failed;
    e.id = id; e.from = from; e.noReply = noReply;
    return e;
}
static Core::Settings channels(int count) {
    Core::Settings s = {};
    const char* names[] = {"MediumFast", "Hiking", "Family"};
    for (int i = 0; i < count; ++i) {
        s.channels[i].enabled = true;
        s.channels[i].pskLen = 16;
        s.channels[i].psk[0] = i;
        strcpy(s.channels[i].label, names[i]);
    }
    return s;
}
static const Message* last(ChatStore& store, const Chat* chat) { return store.message(*chat, chat->count - 1); }

int main(int, char** argv) {
    const std::string folder = std::string(argv[1]) + "/chats";
    {
        ChatStore store;
        CHECK(store.open(folder, 1000));
        store.setChannels(channels(3));
        CHECK(store.chats().size() == 3);

        // Received messages count as unread once, however often they arrive.
        CHECK(store.received(text(1, MEI, EVERYONE, "hello", 1), SELF, 1000));
        CHECK(!store.received(text(1, MEI, EVERYONE, "hello", 1), SELF, 1001));
        CHECK(store.received(text(2, MEI, SELF, "到了嗎?"), SELF, 1002));
        CHECK(store.unread(true, false) == 1 && store.unread(false, true) == 1);
        CHECK(store.chats()[0].key == MEI && !strcmp(store.chats()[0].name, "Mei"));
        CHECK(!strcmp(store.chats()[1].preview, "MEI: hello"));

        // Delivery: a neighbor's relay is not the person's own answer.
        Chat* chat = store.sending(*store.find(MEI, false), 50, SELF, "ME", "yes", 0, 1003);
        CHECK(chat && chat->unread == 0);
        CHECK(store.delivery(answer(50, JO, true)) && last(store, chat)->delivery == Delivery::Sent);
        CHECK(store.delivery(answer(50, MEI, true)) && last(store, chat)->delivery == Delivery::Confirmed);
        CHECK(!store.delivery(answer(50, SELF, false, true)) && last(store, chat)->delivery == Delivery::Confirmed);
        CHECK(!store.delivery(answer(999, MEI, true)));
        chat = store.sending(*store.channelBySlot(1), 51, SELF, "ME", "all?", 0, 1004);
        CHECK(store.delivery(answer(51, SELF, false, true)) && last(store, chat)->delivery == Delivery::Sent);
        chat = store.sending(*store.find(MEI, false), 52, SELF, "ME", "lost", 0, 1005);
        CHECK(store.delivery(answer(52, SELF, false, true)) && last(store, chat)->delivery == Delivery::Failed);

        // Written in the phone app: it belongs to the person it goes to.
        chat = store.received(text(60, SELF, MEI, "from the phone"), SELF, 1006);
        CHECK(chat && chat->key == MEI && last(store, chat)->outgoing() && chat->unread == 0);

        // Reactions attach to their message, and two that start alike stay apart.
        Core::Event r = text(61, MEI, SELF, "👋");
        r.emoji = true;
        r.replyTo = 60;
        CHECK(store.received(r, SELF, 1007) && last(store, store.find(MEI, false))->reactions[0] == 4);
        CHECK(!store.received(r, SELF, 1007));
        r.replyTo = 12345;
        CHECK(!store.received(r, SELF, 1007));

        // A long text is cut between characters.
        std::string lots;
        for (int i = 0; i < 100; ++i) lots += "幾";
        chat = store.received(text(62, MEI, SELF, lots.c_str()), SELF, 1008);
        CHECK(chat && strlen(last(store, chat)->text) % 3 == 0 && strlen(last(store, chat)->text) > 200);
        CHECK(!store.received(text(63, MEI, EVERYONE, "unknown channel", 7), SELF, 1009));
    }
    {
        // Restart: everything is still there.
        ChatStore store;
        CHECK(store.open(folder, 1000));
        store.setChannels(channels(3));
        Chat* mei = store.find(MEI, false);
        CHECK(mei && mei->count == 5 && mei->unread == 1 && mei->firstUnread == 4 && !strcmp(mei->tag, "MEI"));
        CHECK(!strcmp(store.message(*mei, 0)->text, "到了嗎?"));
        CHECK(store.channelBySlot(1)->unread == 0 && store.channelBySlot(1)->count == 2);
        store.markRead(*mei);

        // A removed channel keeps its messages; one that never had any disappears.
        store.setChannels(channels(1));
        CHECK(store.chats().size() == 3 && !store.channelBySlot(1));
        store.setChannels(channels(3));
        CHECK(store.channelBySlot(1) && store.channelBySlot(1)->count == 2);
    }
    {
        // The power went while a message was being written, and while the index was being replaced.
        FILE* f = fopen((folder + "/d00000201.msg").c_str(), "ab");
        fwrite("half a record", 13, 1, f);
        fclose(f);
        rename((folder + "/index").c_str(), (folder + "/index.new").c_str());
        ChatStore store;
        CHECK(store.open(folder, 1000));
        store.setChannels(channels(3));
        Chat* mei = store.find(MEI, false);
        CHECK(mei && mei->count == 5);
        mei = store.received(text(70, MEI, SELF, "after the cut"), SELF, 2000);
        CHECK(mei && mei->count == 6 && !strcmp(last(store, mei)->text, "after the cut"));
        CHECK(!strcmp(store.message(*mei, 5)->text, "after the cut") && store.message(*mei, 4)->id == 62);
        store.remove(*mei);
        CHECK(!store.find(MEI, false) && access((folder + "/d00000201.msg").c_str(), F_OK));
    }
    {
        // Trimming keeps the newest messages, and a confirmation still finds its message.
        ChatStore store;
        CHECK(store.open(std::string(argv[1]) + "/small", 20));
        store.setChannels(channels(1));
        Chat* chat = nullptr;
        for (uint32_t i = 0; i < 21; ++i) {
            char s[16];
            snprintf(s, sizeof(s), "message %u", i);
            chat = i == 15 ? store.sending(*store.channelBySlot(0), 500, SELF, "ME", s, 0, 100 + i)
                           : store.received(text(100 + i, JO, EVERYONE, s), SELF, 100 + i);
        }
        CHECK(chat && chat->count == 10 && !strcmp(last(store, chat)->text, "message 20"));
        CHECK(store.delivery(answer(500, JO, true)) && store.message(*chat, 4)->id == 500);
        CHECK(store.message(*chat, 4)->delivery == Delivery::Confirmed);

        // More people than fit: the quietest leaves the list, and returns with their messages.
        for (uint32_t i = 0; i < 40; ++i) CHECK(store.received(text(1000 + i, 0x5000 + i, SELF, "hi"), SELF, 3000 + i));
        CHECK(store.chats().size() == 32 && !store.find(0x5000, false) && store.channelBySlot(0));
        Chat* back = store.received(text(2000, 0x5000, SELF, "again"), SELF, 4000);
        CHECK(back && back->count == 2 && store.chats()[0].key == 0x5000);
    }
    {
        // Without storage nothing crashes, and the list still shows what came in.
        ChatStore store;
        store.setChannels(channels(1));
        Chat* chat = store.received(text(1, JO, EVERYONE, "hello"), SELF, 1);
        CHECK(chat && chat->count == 0 && !store.message(*chat, 0));
    }
    printf(failures ? "%d FAILED\n" : "OK\n", failures);
    return failures != 0;
}
