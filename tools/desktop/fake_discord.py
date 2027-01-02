"""A small stand-in for the parts of Discord PadChat uses. Made-up data only.
   python3 fake_discord.py [--lag SECONDS] [--drop EVERY_NTH]"""
import argparse, base64, hashlib, json, os, re, socket, struct, sys, threading, time, zlib
from email.parser import BytesParser
from email.policy import default
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

A = argparse.ArgumentParser()
A.add_argument("--lag", type=float, default=0.05)
A.add_argument("--drop", type=int, default=0)
A.add_argument("--lose-send", action="store_true", help="lose the answer to the first send")
A.add_argument("--port", type=int, default=8765)
args = A.parse_args()
count, lock, nonces = [0], threading.Lock(), {}

def user(i, name, shown):
    return {"id": str(i), "username": name, "global_name": shown, "avatar": None}
ME, ZERO, NOA, FROG, NEW = (user(100, "testuser", "Tester"), user(101, "1.10", "1.10"), user(102, "n0ar1", "N0AR1"),
                            user(103, "frogking", "Frog King"), user(104, "cheese.eater", "Cheese eater"))
def msg(i, who, text, mentions=(), everyone=False):
    return {"id": str(i), "author": who, "content": text, "mentions": list(mentions), "mention_everyone": everyone,
            "timestamp": "2027-01-01T19:%02d:00+00:00" % (i % 60), "attachments": [], "embeds": []}
MESSAGES = {"300": [msg(1000, NOA, "hey, is this the test channel?"),
                    msg(1001, ZERO, "yes go to <#301> for PadChat", []),
                    msg(1002, FROG, "<@101> <@100> look at this", [ZERO, ME]),
                    msg(1003, NOA, "ping <@&900> and @everyone", [], True),
                    msg(1004, ZERO, "a longer line to check wrapping with a mention in the middle of it, <@103> " * 3, [FROG])],
            "301": [msg(1100, ZERO, "<@100>", [ME])], "500": [msg(1200, NOA, "dm hello")]}
REL = [{"id": "102", "type": 1, "user": NOA}, {"id": "103", "type": 3, "user": FROG}, {"id": "104", "type": 4, "user": NEW}]

FILES = {"notes.txt": b"saved from the fake CDN\n" * 1000}
MESSAGES["500"].append(dict(msg(1201, NOA, "here is the file"), attachments=[{"filename": "notes.txt",
    "content_type": "text/plain", "url": "http://127.0.0.1:%d/cdn/attachments/1/notes.txt" % args.port}]))

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, status, body=None):
        data = b"" if body is None else json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def handle_one(self, method):
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n)
        if self.headers.get("Content-Type", "").startswith("multipart/"):  # a file upload
            kind = b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n"
            parts = BytesParser(policy=default).parsebytes(kind + raw).iter_parts()
            body = {"content": ""}
            for p in parts:
                if p.get_param("name", header="content-disposition") == "files[0]":
                    data = p.get_payload(decode=True)
                    FILES[p.get_filename()] = data
                    body["file"] = p.get_filename()
                    print("UPLOAD %s %d bytes sha256 %s auth=%s" % (p.get_filename(), len(data),
                          hashlib.sha256(data).hexdigest(), self.headers.get("Authorization")), flush=True)
        else:
            body = json.loads(raw or b"{}")
        time.sleep(args.lag)
        with lock:
            count[0] += 1
            drop = bool(args.drop) and count[0] % args.drop == 0
            if args.lose_send and method == "POST" and self.path.endswith("/messages"):
                args.lose_send, drop = False, True
        print("%.2f %s %s%s %s" % (time.time(), method, self.path, " DROPPED" if drop else "", body if method != "GET" else ""), flush=True)
        path = self.path.split("?")[0]
        if path.startswith("/cdn/attachments/"):
            data = FILES.get(path.rsplit("/", 1)[1])
            print("CDN %s token_sent=%s" % (path, "Authorization" in self.headers), flush=True)
            self.send_response(200 if data is not None else 404)
            self.send_header("Content-Length", str(len(data or b"")))
            self.end_headers()
            self.wfile.write(data or b"")
            return
        status, out = self.route(method, path, body)
        if drop:  # the request was handled, but the answer never arrives
            self.close_connection = True
            return
        self.send(status, out)
    def route(self, method, path, body):
        if path.startswith("/cdn"): return 404, None
        if path == "/api/users/@me": return 200, ME
        if path == "/api/users/@me/guilds": return 200, [{"id": "200", "name": "PadChat Testers", "icon": None}, {"id": "201", "name": "Football Club", "icon": None}]
        if path == "/api/users/@me/channels":
            if method == "POST":
                who = {u["id"]: u for u in (ZERO, NOA, FROG, NEW)}[body["recipients"][0]]
                return 200, {"id": "50" + who["id"][-1], "type": 1, "recipients": [who], "last_message_id": "9"}
            return 200, [{"id": "500", "type": 1, "recipients": [NOA], "last_message_id": "1200"}]
        if re.match(r"/api/guilds/\d+/channels", path):
            return 200, [{"id": "400", "type": 4, "name": "text channels", "position": 0},
                         {"id": "300", "type": 0, "name": "general", "position": 0, "parent_id": "400"},
                         {"id": "301", "type": 0, "name": "\uff5cpadchat-test", "position": 1, "parent_id": "400"},
                         {"id": "302", "type": 2, "name": "Lounge", "position": 0, "parent_id": "400"}]
        if re.match(r"/api/guilds/\d+/roles", path): return 200, [{"id": "900", "name": "Testers"}]
        m = re.match(r"/api/channels/(\d+)/messages", path)
        if m:
            have = MESSAGES.setdefault(m[1], [])
            if method == "POST":
                with lock:
                    if body.get("nonce") in nonces: return 200, nonces[body["nonce"]]
                    ids = re.findall(r"<@(\d+)>", body["content"])
                    new = msg(2000 + len(nonces), ME, body["content"], [u for u in (ZERO, NOA, FROG, NEW) if u["id"] in ids])
                    have.append(new); nonces[body.get("nonce")] = new
                return 200, new
            return 200, [] if "before=" in self.path else list(reversed(have))
        if path == "/api/users/@me/relationships":
            if method == "POST":
                if body["username"] == "nobody": return 400, {"message": "No user with that username.", "code": 80004}
                REL.append({"id": "555", "type": 4, "user": user(555, body["username"], body["username"])})
                return 204, None
            return 200, REL
        m = re.match(r"/api/users/@me/relationships/(\d+)", path)
        if m:
            for r in list(REL):
                if r["id"] == m[1]:
                    if method == "PUT": r["type"] = 1
                    else: REL.remove(r)
            return 204, None
        if re.match(r"/api/users/\d+/profile", path): return 200, {"user_profile": {"bio": "Made-up bio for testing."}, "user": {}}
        return 404, {"message": "Unknown"}
    def do_GET(self): self.handle_one("GET")
    def do_POST(self): self.handle_one("POST")
    def do_PUT(self): self.handle_one("PUT")
    def do_DELETE(self): self.handle_one("DELETE")

# ---- the gateway: a bare WebSocket server ---------------------------------
def ws_out(c, obj=None, close=None):
    data = struct.pack(">H", close) if close else json.dumps(obj).encode()
    op, n = 0x88 if close else 0x81, len(data)
    head = bytes([op, n]) if n < 126 else bytes([op, 126]) + struct.pack(">H", n) if n < 65536 else bytes([op, 127]) + struct.pack(">Q", n)
    c.sendall(head + data)
def ws_in(r):
    a, b = r.read(2)
    n = b & 127
    if n == 126: n = struct.unpack(">H", r.read(2))[0]
    elif n == 127: n = struct.unpack(">Q", r.read(8))[0]
    mask = r.read(4)
    return a & 15, bytes(x ^ mask[i % 4] for i, x in enumerate(r.read(n)))
def state(who, channel, **more):
    return dict({"user_id": who["id"], "channel_id": channel, "guild_id": "200", "member": {"user": who}}, **more)
def later(c):
    time.sleep(3)
    ws_out(c, {"op": 0, "s": 2, "t": "VOICE_STATE_UPDATE", "d": state(FROG, "302")})
    new = msg(1005, NOA, "pushed over the gateway")
    MESSAGES["300"].append(new)
    ws_out(c, {"op": 0, "s": 3, "t": "MESSAGE_CREATE", "d": dict(new, channel_id="300")})
    print("GATEWAY pushed", flush=True)
    if os.environ.get("GW_DROP"):
        time.sleep(1); ws_out(c, close=4000)
def client(c):
    r = c.makefile("rb")
    head = b""
    while not head.endswith(b"\r\n\r\n"): head += r.read(1)
    key = re.search(rb"(?i)sec-websocket-key: (\S+)", head)[1]
    accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
    c.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + b"\r\n\r\n")
    ws_out(c, {"op": 10, "d": {"heartbeat_interval": 1000}})
    try:
        while True:
            op, data = ws_in(r)
            if op != 1: continue
            m = json.loads(data)
            print("GATEWAY op %s" % m["op"], flush=True)
            if m["op"] == 1: ws_out(c, {"op": 11})
            elif m["op"] == 2:
                big = [dict(user(9000 + i, "filler%d" % i, "F" * 60), note="x" * 200) for i in range(2000)]  # READY is large
                ws_out(c, {"op": 0, "s": 1, "t": "READY", "d": {"session_id": "sess1", "resume_gateway_url": "ws://127.0.0.1:8766",
                    "users": big, "guilds": [{"id": "200", "members": [{"user": NOA}],
                    "voice_states": [{"user_id": "102", "channel_id": "302", "self_mute": True}]}]}})
                threading.Thread(target=later, args=(c,), daemon=True).start()
            elif m["op"] == 4:
                d = m["d"]
                print("GATEWAY voice-state channel=%s mute=%s deaf=%s" % (d["channel_id"], d["self_mute"], d["self_deaf"]), flush=True)
                me = {"id": "100", "username": "testuser"}
                ws_out(c, {"op": 0, "s": 5, "t": "VOICE_STATE_UPDATE", "d": dict(state(me, d["channel_id"]), guild_id=d["guild_id"], session_id="vsess", self_mute=d["self_mute"])})
                if d["channel_id"]:
                    ws_out(c, {"op": 0, "s": 6, "t": "VOICE_SERVER_UPDATE", "d": {"token": "vtok", "guild_id": d["guild_id"], "channel_id": d["channel_id"], "endpoint": "fake.invalid"}})
            elif m["op"] == 6:
                print("GATEWAY resume session=%s seq=%s" % (m["d"]["session_id"], m["d"]["seq"]), flush=True)
                ws_out(c, {"op": 0, "s": 4, "t": "RESUMED", "d": {}})
    except Exception:
        pass
def gateway():
    s = socket.create_server(("127.0.0.1", 8766))
    while True:
        threading.Thread(target=client, args=(s.accept()[0],), daemon=True).start()
threading.Thread(target=gateway, daemon=True).start()

# ---- a voice server: encryption version 0, and an echo of what it hears ----
KEY = bytes(range(32))
def voice_client(c):
    r = c.makefile("rb")
    head = b""
    while not head.endswith(b"\r\n\r\n"): head += r.read(1)
    key = re.search(rb"(?i)sec-websocket-key: (\S+)", head)[1]
    accept = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
    c.sendall(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + b"\r\n\r\n")
    ws_out(c, {"op": 8, "d": {"heartbeat_interval": 1000}})
    try:
        while True:
            op, data = ws_in(r)
            if op == 2: print("VOICE binary op %d" % data[0], flush=True)
            if op != 1: continue
            m = json.loads(data)
            if m["op"] == 0:
                print("VOICE identify token=%s session=%s dave=%s" % (m["d"]["token"], m["d"]["session_id"], m["d"]["max_dave_protocol_version"]), flush=True)
                ws_out(c, {"op": 2, "seq": 1, "d": {"ssrc": 7, "ip": "127.0.0.1", "port": 8768, "modes": ["aead_aes256_gcm_rtpsize"]}})
            elif m["op"] == 1:
                ws_out(c, {"op": 4, "seq": 2, "d": {"secret_key": list(KEY), "dave_protocol_version": 0}})
                ws_out(c, {"op": 5, "seq": 3, "d": {"ssrc": 99, "user_id": "101"}})
            elif m["op"] == 3: ws_out(c, {"op": 6, "d": {}})
            elif m["op"] == 5: print("VOICE speaking %s" % m["d"]["speaking"], flush=True)
    except Exception as e:
        print("VOICE closed", flush=True)
def voice_udp():
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.bind(("127.0.0.1", 8768))
    good = 0
    while True:
        p, a = u.recvfrom(4096)
        if len(p) == 74 and p[:2] == b"\0\1":
            u.sendto(struct.pack(">HHI64sH", 2, 70, 7, b"127.0.0.1", a[1]), a)
            continue
        nonce = p[-4:] + bytes(8)
        opus = AESGCM(KEY).decrypt(nonce, p[12:-4], p[:12])  # raises if PadChat sealed it wrongly
        good += 1
        if good in (1, 50): print("VOICE udp packets decrypted: %d (%d opus bytes)" % (good, len(opus)), flush=True)
        head = p[:8] + struct.pack(">I", 99)
        u.sendto(head + AESGCM(KEY).encrypt(nonce, opus, head) + p[-4:], a)
def voice():
    s = socket.create_server(("127.0.0.1", 8767))
    while True:
        threading.Thread(target=voice_client, args=(s.accept()[0],), daemon=True).start()
threading.Thread(target=voice, daemon=True).start()
threading.Thread(target=voice_udp, daemon=True).start()

ThreadingHTTPServer(("127.0.0.1", args.port), H).serve_forever()
