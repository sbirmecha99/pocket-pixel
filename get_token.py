"""Run once on your laptop: logs in to Spotify and writes src/secrets.h."""
import base64, getpass, json, secrets, urllib.parse, urllib.request, webbrowser
from http.server import BaseHTTPRequestHandler, HTTPServer

REDIRECT = "http://127.0.0.1:8888/callback"  # add this exact URI to your Spotify app
client_id = input("Client ID: ").strip()
client_secret = getpass.getpass("Client secret: ").strip()
ssid = input("Wi-Fi name (2.4 GHz): ")
password = getpass.getpass("Wi-Fi password: ")
state = secrets.token_urlsafe(16)
result = {}

class Callback(BaseHTTPRequestHandler):
    def do_GET(self):
        q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
        if q.get("state") == [state] and "code" in q:
            result["code"] = q["code"][0]
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b"Done. Return to the terminal.")

    def log_message(self, *args):
        pass  # keep the auth code out of the terminal

server = HTTPServer(("127.0.0.1", 8888), Callback)
webbrowser.open("https://accounts.spotify.com/authorize?" + urllib.parse.urlencode({
    "client_id": client_id, "response_type": "code", "redirect_uri": REDIRECT,
    "scope": "user-read-currently-playing", "state": state}))
while "code" not in result:
    server.handle_request()

auth = base64.b64encode(f"{client_id}:{client_secret}".encode()).decode()
req = urllib.request.Request(
    "https://accounts.spotify.com/api/token",
    data=urllib.parse.urlencode({"grant_type": "authorization_code",
        "code": result["code"], "redirect_uri": REDIRECT}).encode(),
    headers={"Authorization": "Basic " + auth})
refresh = json.load(urllib.request.urlopen(req))["refresh_token"]

values = {"WIFI_SSID": ssid, "WIFI_PASS": password, "CLIENT_ID": client_id,
          "CLIENT_SECRET": client_secret, "REFRESH_TOKEN": refresh}
with open("src/secrets.h", "w", encoding="utf-8") as f:
    f.write("#pragma once\n")
    for name, value in values.items():
        f.write(f"#define {name} {json.dumps(value, ensure_ascii=False)}\n")
print("Wrote src/secrets.h")
