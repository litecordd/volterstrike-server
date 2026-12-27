VOLTER STRIKE - SERVER (LAN in the browser, QUICK MATCH, online accounts)
=========================================================================

The server opens the game in your browser and lets everyone on the same
Wi-Fi / network play together - in the browser (phones and tablets too)
and with the Windows version. It also runs QUICK MATCH and stores the
online accounts.

THE SERVER IS IN EVERY VERSION
------------------------------
Windows game:  VolterStrike.exe -> LAN MULTIPLAYER -> SERVER ON THIS PC ->
               START SERVER (or PLAY ONLINE -> START SERVER ON THIS PC).
               The server runs inside the game while it is open.
macOS app:     "Volter Strike.app" starts the server by itself (it is built
               once from the bundled source; macOS may ask to install the
               free Command Line Tools - without them the game still runs,
               just without the built-in server).
Separate:      this folder - VolterStrikeServer.exe (Windows),
               VolterStrikeServer.command (macOS), start_server.sh (Linux).
               Keep VolterStrike.html in the same folder as the server.

ON ANOTHER WINDOWS PC THAT STAYS ON
-----------------------------------
Copy this folder, run SERVER_24_7.bat (public mode, restarts by itself,
keeps the PC awake) and once ADD_TO_AUTOSTART.bat (starts with Windows).
Players reach it from the internet with a public ("white") IP and port 8080
forwarded on the router. Step by step (in Russian): SERVER_ON_ANOTHER_PC_RU.txt

ALWAYS ON - FOR EVERYBODY, YOUR PC CAN BE OFF
--------------------------------------------
Put the server on a VPS (a small computer in a data centre that is never
switched off): deploy/install_ubuntu.sh does everything in one command -
24/7 service with autostart, firewall, free HTTPS for your domain, the
browser version and the Yandex Games archive with your address inside.
The games find it through server.txt (Windows / macOS) - one line with
the address. Step by step (in Russian): deploy/README_VPS.txt
Manual / any Linux:   ./vs_server --public --port 8080 --data ./data
Docker:               docker compose -f deploy/docker-compose.yml up -d --build

START (separate server)
-----------------------
Windows:  double-click VolterStrikeServer.exe
          (SmartScreen: "More info" -> "Run anyway"; Windows Firewall:
          allow access on PRIVATE networks, otherwise friends can't connect)
macOS:    double-click VolterStrikeServer.command
          - first time: right-click -> Open (or System Settings ->
            Privacy & Security -> Open Anyway)
          - the very first start builds the server; if macOS asks to
            install the free "Command Line Tools", click Install, wait,
            then double-click the file again
Linux:    ./start_server.sh

A window opens with the addresses, and the game opens in your browser:

    Play on this computer:   http://localhost:8080
    Friends on your Wi-Fi:   http://192.168.x.x:8080   (shown in the window)

PLAY
----
QUICK MATCH: PLAY ONLINE -> FIND MATCH. The server puts you into an open
  quick game or creates one; bots fill the free places, the match starts by
  itself (after about 15 s with other players, 40 s if you are alone).
  Windows players and browser players meet in the same games.
LAN: LAN MULTIPLAYER -> CREATE SERVER. Pick mode, map, bots. Friends open
  the http://192.168.x.x:8080 address (or LAN MULTIPLAYER in the Windows
  game) and click the game in the list. Host presses START MATCH.

Keep the server running while you play.

ANOTHER SERVER / SERVER ON THE INTERNET
---------------------------------------
Type the server address in PLAY ONLINE -> SERVER ADDRESS (or PROFILES ->
NEW PROFILE -> ONLINE ACCOUNT -> SERVER ADDRESS) and press CONNECT:
  192.168.1.5:8080           a PC in your network
  play.example.com:8080      a server on the internet (Windows game, browser
                             pages opened over http)
  https://play.example.com   the same server behind HTTPS (needed for pages
                             opened over https, e.g. itch.io)
Leave it empty to use the server the page was opened from / the one on
this PC.

Internet server on a small Linux VPS (any provider, 1 CPU / 512 MB is plenty):
  1. Copy this folder (with VolterStrike.html) to the VPS.
  2. ./start_server.sh --no-browser       (needs gcc or clang)
     Open TCP port 8080 in the VPS firewall.
  3. HTTPS (recommended): point a domain to the VPS, install Caddy and put
     this in /etc/caddy/Caddyfile:
         play.example.com {
             reverse_proxy localhost:8080
         }
     Caddy gets the certificate by itself and passes WebSockets through.
     Then everyone opens https://play.example.com - the game, QUICK MATCH
     and accounts work from there, and web versions hosted elsewhere use
     https://play.example.com as SERVER ADDRESS.
  4. To keep it running after logout, e.g. with systemd:
         [Service]
         WorkingDirectory=/opt/volterstrike/Server
         ExecStart=/opt/volterstrike/Server/vs_server --no-browser
         Restart=always

ONLINE ACCOUNTS
---------------
The server also stores the online accounts (accounts.txt next to the
server or next to VolterStrike.exe for the built-in one; passwords are
salted and hashed, never stored in plain text).
- In the game: PROFILES -> NEW PROFILE -> ONLINE ACCOUNT -> REGISTER.
  This only works while a server is reachable.
- Every account gets an ID between 100 and 100000. Friends add each other
  by ID in FRIENDS.
- Keep accounts.txt to keep the accounts (back it up, copy it with the
  server when you move it).
- Register the admin names (VERZET, ITZ_SOLV1X) yourself first - names are
  unique, the first one to register a name owns it.

OPTIONS
-------
--port 9000      use another port (default 8080; the next free one is
                 used automatically if 8080 is busy)
--no-browser     don't open the browser on start
