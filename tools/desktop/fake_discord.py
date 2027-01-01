"""A small stand-in for the parts of Discord PadChat uses. Made-up data only.
   python3 fake_discord.py [--lag SECONDS] [--drop EVERY_NTH]"""
import argparse, json, re, socket, struct, sys, threading, time, zlib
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
        body = json.loads(self.rfile.read(n) or b"{}")
        time.sleep(args.lag)
        with lock:
            count[0] += 1
            drop = bool(args.drop) and count[0] % args.drop == 0
            if args.lose_send and method == "POST" and self.path.endswith("/messages"):
                args.lose_send, drop = False, True
        print("%.2f %s %s%s %s" % (time.time(), method, self.path, " DROPPED" if drop else "", body if method != "GET" else ""), flush=True)
        path = self.path.split("?")[0]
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
                         {"id": "301", "type": 0, "name": "\uff5cpadchat-test", "position": 1, "parent_id": "400"}]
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

ThreadingHTTPServer(("127.0.0.1", args.port), H).serve_forever()
