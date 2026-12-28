"""Runs two simulated nodes with the UI bridge and checks it against the official Meshtastic client.

Not part of the unit tests: it needs the Linux build and the `meshtastic` Python package.
  tools/build.sh orchid-core-test
  python tools/tests/core_test.py meshtastic/.pio/build/orchid-core-test/<binary> [messages|nodes|remote|app]
Nodes find each other by multicast. To run the groups at once, give each its own network namespace:
  unshare -Urn sh -c "ip link set lo up; ip route add 224.0.0.0/4 dev lo; python tools/tests/core_test.py ..."
"""
import base64
import re
import subprocess
import sys
import tempfile
import threading
import time

import meshtastic.tcp_interface
from meshtastic.protobuf import telemetry_pb2
from meshtastic import portnums_pb2
from pubsub import pub

results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(("PASS " if ok else "FAIL ") + name + (f"  [{detail}]" if detail and not ok else ""), flush=True)


class Node:
    def __init__(self, binary, index):
        self.binary, self.port, self.mac = binary, 4500 + index, f"02000000000{index}"
        self.home = tempfile.mkdtemp(prefix=f"core{index}-")
        self.lines, self.boots, self.client = [], 0, None
        self.start()

    def start(self):
        self.boots += 1
        self.proc = subprocess.Popen(
            [self.binary, "-s", "-d", self.home, "-h", self.mac, "-p", str(self.port)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
            cwd=self.home, env={"HOME": self.home, "PATH": "/usr/bin:/bin"})
        threading.Thread(target=self.read, args=(self.proc,), daemon=True).start()

    def read(self, proc):
        for line in proc.stdout:
            self.lines.append(line.rstrip())

    def send(self, line):
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def ui(self, pattern, start=0, wait=15):
        """First UI line after `start` that matches."""
        end = time.time() + wait
        while time.time() < end:
            for line in self.lines[start:]:
                if line.startswith("UI ") and re.search(pattern, line):
                    return line
            time.sleep(0.1)
        return None

    def state(self, pattern, wait=15):
        end = time.time() + wait
        while time.time() < end:
            mark = len(self.lines)
            self.ensure()
            self.send("state")
            line = self.ui(pattern, mark, 1)
            if line:
                return line
        return None

    def ensure(self):
        """Official settings changes may restart the node; a process that exited is started again."""
        if self.proc.poll() is not None:
            mark = len(self.lines)
            self.start()
            self.ui("ready", mark, 20)

    def connect(self):
        self.client = meshtastic.tcp_interface.TCPInterface("127.0.0.1", portNumber=self.port)
        return self.client

    def close(self):
        if self.client:
            self.client.close()
            self.client = None


def main(binary, group=None):
    a, b = Node(binary, 1), Node(binary, 2)
    try:
        ida, idb = setup(a, b)
        if group in (None, "messages"):
            messages(a, b, ida, idb)
        if group in (None, "remote"):
            administration(a, b, ida, idb)
        if group in (None, "app"):
            app_features(a, b, ida, idb)
        if group in (None, "nodes"):
            nodes(a, b, ida, idb)
    finally:
        for n in (a, b):
            n.close()
            n.proc.kill()
            with open(f"{n.home}/log.txt", "w") as f:
                f.write("\n".join(n.lines))
            print("log:", f"{n.home}/log.txt")
    print(f"{sum(results)}/{len(results)} passed")
    return 0 if all(results) else 1


def setup(a, b):
    check("both nodes start", a.ui("ready", wait=30) and b.ui("ready", wait=30))
    # Region EU_868 on both, and mesh over local multicast instead of radio
    for n in (a, b):
        c = n.connect()
        c.localNode.localConfig.network.enabled_protocols = 1
        c.localNode.writeConfig("network")
        time.sleep(1)
        n.close()
        time.sleep(8)
        n.ensure()
        n.send("lora 3 0 0 5")
        check("UI sets region, preset and hops", n.state("region=EU_868 preset=LongFast .*hop=5", 25))
    time.sleep(8)
    for n in (a, b):
        n.ensure()
    a.send("name ALFA Alfa Node")
    check("UI renames the node", a.state("long=Alfa Node short=ALFA"))
    b.send("name BRVO Bravo Node")
    b.state("short=BRVO")
    time.sleep(9)  # the official firmware restarts 7 s after a rename
    for n in (a, b):
        n.ensure()
        n.state("state", 20)
    ida, idb = [re.search(r"node=(!\w+)", n.state("state")).group(1) for n in (a, b)]
    a.send("announce"), b.send("announce")
    check("A learns B, with its key", a.state(f"node {idb} Bravo Node/BRVO key=1", 30))
    check("B learns A, with its key", b.state(f"node {ida} Alfa Node/ALFA key=1", 30))

    return ida, idb


def messages(a, b, ida, idb):
    seen = []

    def on_receive(packet, interface):  # a named function: pubsub keeps only a weak reference
        seen.append((interface.portNumber, packet))

    pub.subscribe(on_receive, "meshtastic.receive")
    ca, cb = a.connect(), b.connect()
    check("app sees the name set in the UI", ca.getLongName() == "Alfa Node", ca.getLongName())

    def app_saw(node, text):
        end = time.time() + 10
        while time.time() < end:
            if any(p == node.port and k.get("decoded", {}).get("text") == text for p, k in seen):
                return True
            time.sleep(0.1)
        return False

    ma, mb = len(a.lines), len(b.lines)
    a.send("text 1001 ffffffff 0 hello from the keyboard")
    check("UI broadcast reaches the other UI", b.ui(f"UI text id=1001 from={ida}.*hello from the keyboard", mb))
    check("UI broadcast shows in the phone app", app_saw(a, "hello from the keyboard"))
    # Over UDP a node drops its own relayed packets, so the confirmation itself cannot be simulated.
    check("UI broadcast gets an outcome", a.ui("(delivered|failed) id=1001", ma, 40))

    a.send(f"text 1002 {idb[1:]} 0 direct from the keyboard")
    check("UI direct message arrives", b.ui(f"text id=1002 from={ida} to={idb}.*direct from the keyboard", mb))
    check("UI direct message is confirmed by the recipient", a.ui(f"delivered id=1002 from={idb}", ma, 30))

    ca.sendText("broadcast from the app")
    check("app broadcast shows in our UI", a.ui(f"text .*from={ida} .*broadcast from the app", ma))
    check("app broadcast reaches the other UI", b.ui("text .*broadcast from the app", mb))
    time.sleep(3)  # the official firmware limits how fast the app may send
    sent = ca.sendText("direct from the app", destinationId=idb, wantAck=True)
    check("app direct message shows in our UI", a.ui(f"text id={sent.id} from={ida} to={idb}.*direct from the app", ma))
    check("app direct message arrives", b.ui(f"text id={sent.id} .*direct from the app", mb))
    check("app direct message is confirmed in our UI", a.ui(f"delivered id={sent.id} from={idb}", ma, 30))
    check("no message is reported twice", all(
        sum(f"UI text id={i} " in l for l in b.lines) == 1 for i in (1001, 1002, sent.id)))

    a.send(f"reply 1006 {idb[1:]} 0 {sent.id} an answer")
    check("reply names the message it answers", b.ui(f"text id=1006 .*reply={sent.id} emoji=0 text=an answer", mb))
    a.send(f"react 1007 {idb[1:]} 0 {sent.id} \U0001F44D")
    check("reaction arrives as a reaction", b.ui(f"text id=1007 .*reply={sent.id} emoji=1 text=\U0001F44D", mb))

    a.send("text 1003 0badf00d 0 nobody there")
    check("undeliverable message is reported", a.ui("failed id=1003", ma, 90))
    a.send(f"trace 1004 {idb[1:]}")
    check("traceroute answers", a.ui(f"traceroute id=1004 from={idb}", ma, 30))
    a.send("pos 250330000 1215654000 12")
    check("UI position is stored", a.state(f"node {ida} .*pos=1 lat=25033\\d+ lon=121565\\d+"))

    a.send("channel 1 Hiking"), b.send("channel 1 Hiking")
    check("UI adds a channel", a.state("channel 1 primary=0 label=Hiking name=Hiking psk=32"))
    b.state("channel 1 primary=0")
    a.send("text 1005 ffffffff 1 on the second channel")
    check("message on a second channel", b.ui("text id=1005 .*ch=1 .*on the second channel", mb))

    ca.localNode.setOwner("Renamed By App", "APP")
    check("app rename shows in our UI", a.state("long=Renamed By App short=APP"))
    time.sleep(9)
    a.state("state", 20)
    a.send("tz 8")
    check("UI sets the time zone", a.state("tz=8", 25))
    a.ensure()
    a.close()
    c = a.connect()
    c.localNode.localConfig.lora.hop_limit = 4
    c.localNode.writeConfig("lora")
    check("app setting shows in our UI", a.state("hop=4", 25))
    a.ensure()
    mark = len(a.lines)
    a.send("flush")
    check("flush completes", a.ui("flushed 1", mark))
    a.send("regions")
    check("region list has Taiwan", a.ui("region .* TW ", mark))
    for line in a.lines[mark:]:
        if line.startswith("UI region"):
            print("   ", line)

    # A frequency slot that somebody chose
    b.ensure()
    b.send("lora 8 0 0 5")
    check("region starts with its own slot", b.state("region=TW preset=LongFast slot=16", 25))
    time.sleep(8)
    b.ensure()
    b.state("state", 20)
    b.send("sopen 0 Radio")
    b.ui("section Radio.* ready=1")
    b.send("sset Radio Frequency slot=5")
    check("a slot is chosen", b.state("slot=5", 20))
    b.send("lora 8 4 0 5")
    check("it stays with another preset", b.state("preset=MediumFast slot=5", 20))
    b.send("lora 3 4 0 5")
    check("another region starts with its own slot", b.state("region=EU_868 preset=MediumFast slot=1 ", 20))


def verification(node, stage, wait=20):
    end = time.time() + wait
    while time.time() < end:
        mark = len(node.lines)
        node.send("verify")
        line = node.ui(f"verify stage={stage}", mark, 1)
        if line:
            return line
        time.sleep(0.3)
    return None


def remote(node, pattern, wait=40):
    end = time.time() + wait
    while time.time() < end:
        mark = len(node.lines)
        node.send("remote")
        line = node.ui("remote " + pattern, mark, 1)
        if line:
            return line
        time.sleep(0.3)
    return None


def nodes(a, b, ida, idb):
    na, nb = ida[1:], idb[1:]
    for name, on, off in (("favorite", 0, 1), ("ignore", 2, 3), ("mute", 4, 4)):
        flag = {"favorite": "fav", "ignore": "ign", "mute": "mute"}[name]
        a.send(f"node 1 {nb} {on}")
        check(f"{name} sets the flag", a.state(f"node {idb} .*{flag}=1"))
        if name == "mute":
            mark = len(a.lines)
            b.send(f"text 2001 {na} 0 quiet please")
            check("message from a muted node is marked", a.ui("text id=2001 .*muted=1", mark))
        a.send(f"node 1 {nb} {off}")
        check(f"undo {name}", a.state(f"node {idb} .*{flag}=0"))

    b.send("pos 250330000 1215654000 12")
    b.state(f"node {idb} .*pos=1")
    mark = len(a.lines)
    a.send(f"node 2099 {nb} 7")
    check("a node that shares no position says so", a.ui("failed id=2099 .*it does not share this", mark, 45))
    for n in (a, b):
        n.send("share 0 32")
    time.sleep(2)
    # Node info is acknowledged, but not sent again if it went out moments ago.
    for i, (what, expected) in enumerate((("node info", "(answer|delivered)"), ("position", "answer"), ("telemetry", "answer"))):
        a.send(f"node {2100 + i} {nb} {6 + i}")
        check(f"{what} request is answered", a.ui(f"{expected} id={2100 + i}", mark, 45))
        time.sleep(2)
    check("position arrives", a.state(f"node {idb} .*pos=1"))
    # What a node with sensors on USB power sends
    c = b.connect()
    reading = telemetry_pb2.Telemetry()
    reading.environment_metrics.temperature = 21.4
    reading.environment_metrics.barometric_pressure = 1013
    c.sendData(reading, ida, portnums_pb2.PortNum.TELEMETRY_APP)
    check("another node's weather is kept", a.state(f"node {idb} .*weather=21.4C 1013hPa"))
    reading = telemetry_pb2.Telemetry()
    reading.device_metrics.battery_level = 101
    c.sendData(reading, ida, portnums_pb2.PortNum.TELEMETRY_APP)
    check("a node on USB power is told apart", a.state(f"node {idb} .*bat=101 weather=21.4C"))
    b.close()
    for what, query, expected in (
            ("lists everyone", "0 1 0 0", "total=2 rows=2: ALFA BRVO"),
            ("leaves ourselves out", "2 0 0 0", "total=1 rows=1: BRVO"),
            ("starts further down", "1 1 1 0", "total=2 rows=1: BRVO"),
            ("past the end is empty", "1 1 9 0", "total=2 rows=0:"),
            ("finds part of a name", "1 1 0 0 avo n", "total=1 rows=1: BRVO"),
            ("finds an id", f"3 1 0 0 {idb}", "total=1 rows=1: BRVO"),
            ("finds nothing", "0 1 0 0 nobody", "total=0 rows=0:"),
            ("picks one node", f"0 0 5 {nb} nobody", "total=1 rows=1: BRVO")):
        query_mark = len(a.lines)
        a.send("query " + query)
        check(f"node list {what}", a.ui(f"query done=1 {expected}", query_mark))
    a.send("query 0 1 0 0")
    a.send("packets")
    check("radio monitor shows a received packet with its sender", a.ui(f"packet kind=0 from={idb} name=BRVO", mark))
    check("radio monitor shows a sent packet", a.ui(f"packet kind=1 from={ida}", mark))
    a.send("node 2110 0badf00d 8")
    check("request to an absent node fails", a.ui("failed id=2110", mark, 90))

    a.send(f"vstart {nb}")
    shown = verification(b, "show")
    check("other device shows a number", shown)
    check("this device asks for it", verification(a, "enter"))
    if shown:
        number = int(re.search(r"number=(\d+)", shown).group(1))
        a.send(f"vnumber {(number + 1) % 1000000}")
        check("wrong number is refused", verification(a, "enter wrong=1"))
        a.send(f"vnumber {number}")
        codes = [re.search(r"code=(.*)", verification(n, "compare") or "code=").group(1) for n in (a, b)]
        check("both show the same code", codes[0] and codes[0] == codes[1], codes)
        a.send("vfinish 1"), b.send("vfinish 1")
        check("contact is verified on both", a.state(f"node {idb} .*verified=1") and b.state(f"node {ida} .*verified=1"))

    a.send(f"node 1 {nb} 5")
    time.sleep(1)
    check("removed node disappears", not node_listed(a, idb))


def administration(a, b, ida, idb):
    nb = idb[1:]
    a.send(f"ropen {nb}")
    check("a node that has not allowed us refuses", remote(a, "busy=0 .*error=\\[this device is not an admin"))
    key = a.connect().getMyNodeInfo()["user"]["publicKey"]
    a.close()
    cb = b.connect()
    cb.localNode.localConfig.security.admin_key.append(base64.b64decode(key))
    cb.localNode.writeConfig("security")
    time.sleep(10)
    b.close()
    b.ensure()
    b.state("state", 20)
    a.send(f"ropen {nb}")
    check("an allowed device reads its settings", remote(a, "busy=0 have=f .*long=Bravo Node short=BRVO fw=2.* region=3"))
    a.send("rhop 6")
    check("hop limit is changed remotely", remote(a, "busy=0 .*done=\\[Radio settings") and b.state("hop=6"))
    a.send("channel 2 Lake")
    a.state("channel 2 ")
    a.send("rchannels")
    check("its channels are read", remote(a, "busy=0 .*channels=ff "))
    a.send("rchannel 2")
    check("channel is added remotely", b.state("channel 2 primary=0 label=Lake name=Lake psk=32", 40))
    remote(a, "busy=0")
    a.send("rname FAR Far Away")
    check("rename works remotely", b.state("long=Far Away short=FAR", 40))
    time.sleep(10)
    b.ensure()
    b.state("state", 20)

    def change(node, section, setting, wait=60):
        mark = len(node.lines)
        node.send(f"sset {section} {setting}")
        return node.ui("set done=\\[Saved\\]", mark, wait)

    def shows(node, target, section, line, wait=60):
        mark = len(node.lines)
        node.send(f"sopen {target} {section}")
        return node.ui(f"section {section}.* ready=1", mark, wait) and node.ui(f"field {line}", mark, 5)
    check("detailed settings of another node are read", shows(a, idb[1:], "MQTT", "Server=mqtt.meshtastic.org"))
    check("a detailed setting is changed remotely", change(a, "MQTT", "Server=mesh.example.org"))
    time.sleep(12)
    b.ensure()
    b.state("state", 20)
    check("the other node has it", shows(b, "0", "MQTT", "Server=mesh.example.org"))
    check("own detailed settings are changed", shows(b, "0", "Position", "Send position every") and change(b, "Position", "Send position every=3600"))
    mark = len(b.lines)
    b.send("sset Position Send position every=1234")
    check("a value that is not on the list is refused", b.ui("set done=\\[\\] error=\\[that value", mark, 10))
    time.sleep(12)
    b.ensure()
    b.state("state", 20)
    keys = "Administrator key"
    second = base64.b64encode(bytes(range(32))).decode()
    check("own administrators are shown", shows(b, "0", "Admin", keys + " 1=.{44}0"))
    mark = len(b.lines)
    b.send(f"sset Admin {keys} 1=?mistyped")
    check("a mistyped administrator key is refused", b.ui("set done=\\[\\] error=\\[that value", mark, 10))
    check("another administrator is added", change(b, "Admin", f"{keys} 3={second}"))
    time.sleep(12)
    b.ensure()
    b.state("state", 20)
    c = b.connect().localNode.localConfig.security
    check("administrators have no gaps, and the identity stays", [len(k) for k in c.admin_key] == [32, 32] and c.admin_key[1] == bytes(range(32))
          and len(c.private_key) == 32 and b.state(f"node={idb}"), c)
    b.close()
    mark = len(b.lines)
    a.send("rreboot")
    check("restart works remotely", b.ui("ready", mark, 30)) # restarts inside the same process


def node_listed(node, wanted):
    mark = len(node.lines)
    node.send("state")
    time.sleep(1)
    return any(line.startswith(f"UI node {wanted}") for line in node.lines[mark:])


def cli(node, *args, wait=90):
    """The official command line client, which uses the same requests as the phone app."""
    done = subprocess.run([sys.executable, "-m", "meshtastic", "--host", f"127.0.0.1:{node.port}", *args],
                          capture_output=True, text=True, timeout=wait)
    return done.stdout + done.stderr


def app_features(a, b, ida, idb):
    """What a phone does through node A: export and import its settings, and administer node B."""
    folder = tempfile.mkdtemp(prefix="profile-")
    saved, again, file = f"{folder}/saved.yaml", f"{folder}/again.yaml", f"{folder}/app.cfg"

    def settle(node): # a changed setting restarts the node a few seconds later
        time.sleep(12)
        node.ensure()
        node.state("state", 20)
    a.send("channel 1 Lake")
    a.state("channel 1 ")
    time.sleep(3)
    cli(a, "--export-config", saved)
    exported = open(saved).read()
    check("the app exports the settings", "hopLimit: 5" in exported and "channel_url" in exported, exported[:300])
    cli(a, "--set-owner", "Someone Else", "--set-owner-short", "ELSE")
    a.ensure()
    cli(a, "--set", "lora.hop_limit", "2")
    check("the settings are changed", a.state("long=Someone Else short=ELSE.*") and a.state("hop=2"))
    settle(a)
    said = cli(a, "--configure", saved)
    settle(a)
    check("the app imports them again", a.state("long=Alfa Node") and a.state("hop=5"), said[-600:])
    cli(a, "--export-config", again)
    before, after = ({line for line in open(p) if not re.search("time|Time", line)} for p in (saved, again))
    check("a second export is the same", before == after, before ^ after)

    cli(a, "--export-config", file)
    a.send(f"pload {file} 0")
    check("the device recognizes the app's own file", a.ui("profile ok=1 name=Alfa Node region=3 channels=2", wait=10))
    settle(a)

    file, full = f"{folder}/device.cfg", f"{folder}/full.cfg"
    a.send(f"psave {file} 0")
    a.ui("saved", wait=10)
    a.send(f"psave {full} 1")
    a.state("state")
    from meshtastic.protobuf import apponly_pb2, clientonly_pb2
    profile, whole, link = clientonly_pb2.DeviceProfile(), clientonly_pb2.DeviceProfile(), apponly_pb2.ChannelSet()
    profile.ParseFromString(open(file, "rb").read())
    whole.ParseFromString(open(full, "rb").read())
    code = profile.channel_url.split("#")[1]
    link.ParseFromString(base64.urlsafe_b64decode(code + "=" * (-len(code) % 4)))
    check("the device saves a file the app can read", profile.long_name == "Alfa Node" and profile.config.lora.hop_limit == 5
          and [c.name for c in link.settings] == ["", "Lake"], profile)
    check("the private key is only in the file that asked for it", len(profile.config.security.private_key) == 0
          and len(whole.config.security.private_key) == 32)
    ident = a.connect().getMyNodeInfo()["user"]["id"]
    a.close()
    profile.long_name, profile.short_name, profile.config.lora.hop_limit = "From A File", "FILE", 3
    profile.module_config.telemetry.device_update_interval = 7200
    del link.settings[1]
    link.settings.add(name="Forest", psk=bytes(range(32)))
    link.settings.add(name="River", psk=bytes(range(1, 33)))
    profile.channel_url = "https://meshtastic.org/e/#" + base64.urlsafe_b64encode(link.SerializeToString()).decode().rstrip("=")
    open(file, "wb").write(profile.SerializeToString())
    a.send(f"pload {file} 0")
    settle(a)
    check("the device loads a file from the app", a.state("long=From A File short=FILE", 25) and a.state("hop=3")
          and a.state("channel 1 .*name=Forest") and a.state("channel 2 .*name=River"))
    c = a.connect()
    check("its identity stays, its modules follow the file", c.getMyNodeInfo()["user"]["id"] == ident
          and c.localNode.moduleConfig.telemetry.device_update_interval == 7200)
    a.close()
    a.send("name BACK Back Again")
    a.send(f"psave {file} 0")
    a.ui("saved", len(a.lines) - 1, 10)
    settle(a)
    cli(a, "--set-owner", "Someone Else")
    settle(a)
    said = cli(a, "--configure", file)
    settle(a)
    check("the app loads a file from the device", a.state("long=Back Again short=BACK"), said[-600:])
    open(file, "wb").write(b"not a settings file")
    a.send(f"pload {file} 0")
    check("another file is refused", a.ui("profile ok=0", wait=10))

    key = a.connect().getMyNodeInfo()["user"]["publicKey"]
    a.close()
    check("the app cannot administer a node that has not allowed it", "hopLimit" not in cli(a, "--dest", idb, "--get", "lora.hop_limit"))
    cb = b.connect()
    cb.localNode.localConfig.security.admin_key.append(base64.b64decode(key))
    cb.localNode.writeConfig("security")
    time.sleep(10)
    b.close()
    b.ensure()
    b.state("state", 20)
    cli(a, "--dest", idb, "--set-owner", "Remote Name", "--set-owner-short", "RMT")
    check("the app renames another node", b.state("long=Remote Name short=RMT", 40))
    time.sleep(8)
    b.ensure()
    b.state("state", 20)
    said = cli(a, "--dest", idb, "--set", "lora.hop_limit", "6")
    check("the app changes another node's radio settings", b.state("hop=6", 40), said[-300:])


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:3]))
