"""ztos-soundd's outputs: headphones in and out, the shell's switch, the volume.
On a made-up PipeWire (no sound, no phone): make check-sound-outputs"""
import importlib.machinery, importlib.util, pathlib, re, subprocess, sys, unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
loader = importlib.machinery.SourceFileLoader("soundd", str(ROOT / "rootfs/overlay/usr/local/bin/ztos-soundd"))
sys.dont_write_bytecode = True
sd = importlib.util.module_from_spec(importlib.util.spec_from_loader("soundd", loader))
loader.exec_module(sd)
SPK, HP, BT = "alsa.Speaker", "alsa.Headphones", "bluez_output.X"


class Alive:
    def poll(self): return None
    def terminate(self): pass
    def wait(self, t=None): pass


class Fake(sd.Daemon):
    """The parts that talk to PipeWire, on a small model of it."""
    def __init__(self):
        self.jack, self.bt, self.builds = False, False, 0
        self.vol = {SPK: 65536, HP: 65536, BT: 40000, sd.SINK: 65536}
        self.asked = {}
        self.default, self.out_at, self.streams = SPK, None, {"music": SPK}
        super().__init__()
        self.cfg = sd.default_config()
    def load(self): pass
    def touch_save(self): pass
    def write_state(self): pass
    def open_cli(self): pass
    def pw_dump(self):
        def route(name, dev, there): return {"name": name, "direction": "Output", "available": there, "devices": [dev]}
        def sink(i, name, card, prof, pri): return {"id": i, "type": "x:Node", "info": {"props": {"media.class": "Audio/Sink",
            "node.name": name, "device.id": card, "card.profile.device": prof, "priority.session": pri}}}
        d = [{"id": 50, "type": "x:Device", "info": {"params": {
                "Route": [dict(route("[Out] Speaker", 3, "unknown"), device=3)],
                "EnumRoute": [route("[Out] Headphones", 2, "yes" if self.jack else "no"), route("[Out] Speaker", 3, "unknown")]}}},
             sink(51, HP, 50, 2, 689), sink(52, SPK, 50, 3, 721), {"id": 9, "type": "x:Node", "info": None}]
        return d + ([sink(60, BT, 61, 0, 1010)] if self.bt else [])
    def names(self): return [HP, SPK] + ([BT] if self.bt else []) + ([sd.SINK] if self.node_id else [])
    def pactl_json(self, what):
        if what == "sinks":
            return [{"index": i, "name": n, "volume": {"l": {"value": self.vol[n]}, "r": {"value": self.vol[n]}}} for i, n in enumerate(self.names())]
        if not self.node_id or self.out_at is None: return []
        at = self.names().index(self.out_at) if self.out_at in self.names() else 4294967295	# (its sink is gone)
        return [{"index": 7, "sink": at, "properties": {"node.name": sd.SINK + ".out"}}] + [
            {"index": 20 + i, "sink": self.names().index(at), "properties": {"node.name": n, **self.asked.get(n, {})}} for i, (n, at) in enumerate(self.streams.items())]
    def set_volume(self, name, value):
        self.vol[name] = value
        self.loudest = max(getattr(self, "loudest", 0), self.heard())
    def heard(self): return self.vol[sd.SINK] * self.vol[self.out_at or SPK] / 65536
    def rebuild(self):
        if self.target:
            self.stop_chain()
            self.builds += 1
            self.chain, self.node_id, self.out_at, self.default_ok = Alive(), 90, self.target, True
            self.graph_key = self.cfg["profiles"][self.active]["spatial"]
            self.set_default()
    def get_default(self): return self.default
    def set_default(self): self.default, self.default_ok = sd.SINK, True
    def look(self):
        for _ in range(3):
            self.eval_at = 0
            self.evaluate(); self.check_default()
            if not self.eval_at: break


def run(cmd, **k):
    if cmd[1] == "move-sink-input":
        if cmd[2] == "7": now.out_at = cmd[3]
        else: now.streams[list(now.streams)[int(cmd[2]) - 20]] = cmd[3]
    return subprocess.CompletedProcess(cmd, 0)


class Outputs(unittest.TestCase):
    def setUp(self):
        global now
        now = self.d = Fake()
        real = sd.subprocess.run
        sd.subprocess.run = run
        self.addCleanup(setattr, sd.subprocess, "run", real)
        self.d.look()
    def test_headphones_in_and_out(self):
        d = self.d
        self.assertEqual((d.out_at, d.active), (SPK, "speaker"))
        d.jack = True; d.look(); self.assertEqual((d.out_at, d.active), (HP, "headphones"))
        d.jack = False; d.look(); self.assertEqual((d.out_at, d.active), (SPK, "speaker"))
        self.assertEqual(d.builds, 1)	# moved, with no gap
    def test_the_shells_switch(self):
        d = self.d
        d.jack = True; d.look()
        d.default = SPK; d.look(); self.assertEqual((d.out_at, d.default), (SPK, sd.SINK))
        d.look(); self.assertEqual(d.out_at, SPK)	# the choice stays, headphones in
        d.default = HP; d.look(); self.assertEqual(d.out_at, HP)
        d.jack = False; d.look(); self.assertEqual(d.out_at, SPK)	# chosen, and pulled out
        d.default = SPK; d.look(); d.jack = True; d.look(); self.assertEqual(d.out_at, HP)	# newly in: they win again
    def test_an_empty_jack_cannot_be_chosen(self):
        d = self.d
        d.default = HP; d.look(); self.assertEqual((d.out_at, d.default), (SPK, sd.SINK))
    def test_the_chain_sent_astray_comes_back(self):
        d = self.d
        for wrong in (HP, sd.SINK):
            d.out_at = wrong; d.keep_route(); self.assertEqual(d.out_at, SPK)
    def test_strays_go_through_the_chain(self):
        d = self.d
        self.assertEqual(d.streams, {"music": sd.SINK})
        d.streams.update(music=HP, own=SPK); d.asked["own"] = {"target.object": SPK}
        d.keep_route(); self.assertEqual((d.streams, d.out_at), ({"music": sd.SINK, "own": SPK}, SPK))
    def test_bluetooth_then_jack(self):
        d = self.d
        d.bt = True; d.look(); self.assertEqual((d.out_at, d.vol[BT]), (BT, 40000))
        d.jack = True; d.look(); self.assertEqual(d.out_at, HP)
        d.jack = False; d.look(); self.assertEqual(d.out_at, BT)
        d.bt = False; d.look(); self.assertEqual(d.out_at, SPK)
    def test_volume_is_the_chains(self):
        d = self.d
        d.vol[SPK], d.vol[sd.SINK], d.loudest = 23593, 65536, 0	# as after a start: the shell set the speaker
        d.keep_route(); self.assertEqual((d.vol[sd.SINK], d.vol[SPK]), (23593, 65536)); self.assertLessEqual(d.loudest, 23593)
        d.vol[sd.SINK] = 30000; d.keep_route(); self.assertEqual((d.vol[sd.SINK], d.vol[SPK]), (30000, 65536))
        d.jack = True; d.look(); self.assertEqual(d.vol[sd.SINK], 30000)
        d.stop_chain(); self.assertEqual((d.vol[SPK], d.vol[HP]), (30000, 30000))	# not full without the chain
        d.look(); self.assertEqual((d.vol[sd.SINK], d.vol[HP]), (30000, 65536))
    def test_the_chains_stream_is_gone(self):
        d = self.d
        d.out_at = None; d.keep_route(); self.assertEqual(d.builds, 1); self.assertTrue(d.route_at)
        d.keep_route(); d.look(); self.assertEqual((d.builds, d.out_at), (2, SPK))
    def test_nothing_there(self):
        d = self.d
        d.pw_dump = lambda: []; d.look(); self.assertIsNone(d.target)


class ShellList(unittest.TestCase):
    """The shell's list of outputs (OUTPUTS_SH), as pactl's text goes through it."""
    def test_list(self):
        src = (ROOT / "ztmetro/ztmetro.c").read_text()
        text = re.search(r"#define OUTPUTS_SH((?: \\\n|.)*?)\nstatic", src, re.S).group(1)
        sh = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', text)).encode().decode("unicode_escape")
        import tempfile, os
        with tempfile.TemporaryDirectory() as t:
            pathlib.Path(t, "pactl").write_text("""#!/bin/sh
[ "$1" = get-default-sink ] && { echo ztos-eq; exit; }
printf 'Sink #1\\n\\tName: hp\\n\\tDescription: Headphones\\n\\tPorts:\\n\\t\\t[Out] Headphones: Headphones (type: Headphones, priority: 30, availability group: Headphone, '"$JACK"')\\n\\tActive Port: [Out] Headphones\\n'
printf 'Sink #2\\n\\tName: spk\\n\\tDescription: Speaker\\n\\tPorts:\\n\\t\\t[Out] Speaker: Speaker (type: Speaker, priority: 200, availability unknown)\\n\\tActive Port: [Out] Speaker\\n'
printf 'Sink #3\\n\\tName: ztos-eq\\n\\tDescription: ztOS Sound\\n'
"""); os.chmod(t + "/pactl", 0o755)
            pathlib.Path(t, "ztos-sound-state.json").write_text('{"active": "speaker", "target": "spk", "target_desc": "Speaker"}')
            for jack, want in (("not available", "*|spk|Speaker\n"), ("available", "-|hp|Headphones\n*|spk|Speaker\n")):
                subprocess.run(["sh", "-c", sh], check=True, env=dict(os.environ, PATH=t + ":" + os.environ["PATH"], XDG_RUNTIME_DIR=t, JACK=jack))
                self.assertEqual(pathlib.Path(t, "ztos-outputs").read_text(), want)


unittest.main()
