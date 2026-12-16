*This project has been created as part of the 42 curriculum by fgroo, rtwobie, Fraidopoteto.*

## Description

`ircserv` is an IRC server written in C++98. A real IRC client (tested with irssi) connects
over TCP, authenticates, joins channels, and exchanges messages — the server speaks the
protocol, not a private dialect.

- **Single event loop.** One `epoll` instance drives everything: the listening socket, every
  client socket, reads and writes. No `fork()`, no threads, no per-client process.
- **Non-blocking I/O only.** Every descriptor is `O_NONBLOCK`; `recv`/`send` are never
  relied on via `errno` after `EAGAIN` — readiness comes from epoll.
- **Connection gating.** A client must complete `PASS` → `NICK` → `USER` in that order
  before any other command is accepted.
- **Channel modes:** `MODE` supports `+i` (invite-only), `+t` (topic restricted to operators),
  `+k <key>`, `+l <limit>`, and `+o <nick>` to grant operator status.
- **Commands:** `PASS`, `NICK`, `USER`, `JOIN`, `PART`, `PRIVMSG` (channels and private
  messages), `KICK`, `INVITE`, `TOPIC`, `MODE`, `PING`/`PONG`, `QUIT`. `USERS` and `SUMMON`
  answer with the RFC-disabled numerics instead of being implemented.
- **Channel state** is kept in maps that are re-keyed on nickname change, so operators,
  members, and invites stay consistent across renames, disconnects, and reconnects.
- **Hard caps:** 512 simultaneous connections, 512 bytes per message, 42 joined channels
  per client. The server refuses rather than degrades.
- **Numeric replies** are sourced from the configured server name, so replies match what
  clients expect from a real server.

## Instructions

### Build

```sh
make          # builds ./ircserv (C++98, -Wall -Wextra -Werror)
make DEBUG=1  # -g3 -O0
make ASAN=1   # address sanitizer
make LSAN=1   # leak sanitizer
```

Required rules: `all`, `clean`, `fclean`, `re`.

### Run

```sh
./ircserv <port> <password>
```

Both arguments are mandatory. A client that connects without the right `PASS` is refused.

### Test with a reference client

```sh
irssi -n yournick -c 127.0.0.1 -p <port>
# in irssi:
/connect -password=***
# or:
irssi -n yournick
/connect localhost <port> <password>
```

## Resources

- https://modern.ircdocs.horse/#clients
- https://www.rfc-editor.org/info/rfc1459/
- https://www.rfc-editor.org/info/rfc2810/
- https://www.rfc-editor.org/info/rfc2812/

- https://eli.thegreenplace.net/2017/concurrent-servers-part-5-redis-case-study/
- https://www.dre.vanderbilt.edu/~schmidt/PDF/reactor-siemens.pdf
- https://modern.ircdocs.horse/
- https://www.rubberducking.com/2018/05/the-various-kinds-of-io-blocking-non.html

### AI usage

- AI helped in:
- Writing the README.md
- Writing PR descriptions
- debugging
- general research
