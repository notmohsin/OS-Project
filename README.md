# Multi-User Client-Server Messaging (OS Group Project)

This is a small chat system in C++ for Linux. It has one **server** process and many **client** processes, which talk over TCP sockets. Users can:

- log in by name
- see who is online
- send messages, which arrive in real time, or at the next login if the receiver is offline
- read and delete their message history

The server stores all messages in a text file, so history survives a server restart.

> **How to run it:** see **[USAGE.md](USAGE.md)**. It covers building, starting the server, every client command, running on several machines, the demo script and troubleshooting.
>
> **How the code works:** see **[GUIDE.md](GUIDE.md)**. It walks through every function, the locks, step-by-step traces of each scenario, practice modifications and likely examiner questions.

## Quick start

```bash
make            # build ./server and ./client
make test       # run the unit tests (expect: 50 passed, 0 failed)
./server        # terminal 1 - stop with Ctrl+C or by typing: quit
./client        # terminal 2, 3, ... then type: connect 127.0.0.1 alice
```

## Design goals

The code is deliberately small, so that every member of the group can explain any part of it and change it on the spot:

- About 600 lines of program code plus about 200 lines of tests. Roughly 40% of all lines are comments.
- It uses only basic C++: `string`, `vector`, `map`, `thread`, `mutex`.
- It needs no external libraries. Storage is plain text files.
- Every command is handled by one `if / else if` chain, so a change always goes in a predictable place.

## Files

| File | Rubric area | What it does | Owner |
|---|---|---|---|
| `common.h` | Networking | Port, protocol description, `sendLine()` / `recvLine()`, string helpers | |
| `server.cpp` | Threading + signals | Listening socket, `select()` loop, one thread per client, Ctrl+C shutdown | |
| `commands.h/.cpp` | Command handling | LOGIN / SEND / GET / DELETE / LIST / QUIT, online-users list | |
| `storage.h/.cpp` | Database | `users.txt` + `messages.txt` flat-file storage | |
| `client.cpp` | Client | CLI loop + receiver thread for real-time messages | |
| `tests.cpp` | Unit tests | 50 checks: helpers, storage, commands, concurrency | |
| `users.txt` | Configuration | The list of users who are allowed to log in | |
| `Makefile` | Build | `make`, `make test`, `make clean` | |

## Architecture

```
  CLIENT PROCESS (one per user)                  SERVER PROCESS (one)
 +------------------------------+          +--------------------------------------------+
 |  main thread                 |          |  main thread                               |
 |   reads keyboard, sends      |  TCP     |   select() on listen socket + keyboard     |
 |   SEND/GET/DELETE/LIST/QUIT -+--------->|   accept() -> starts a clientThread        |
 |                              |  port    |   Ctrl+C -> broadcast SHUTDOWN, join all   |
 |  receiver thread             |  5555    |                                            |
 |   prints MSG/OK/INFO/ERR <---+----------+-- clientThread (one per connected client)  |
 |   exits on SHUTDOWN          |          |     handleLogin() / handleCommand()        |
 +------------------------------+          |          |                    |             |
                                           |          v                    v             |
       (more clients, same shape)          |   onlineUsers map      messages vector     |
                                           |   [onlineMutex]        [storageMutex]      |
                                           +-----------------------------|--------------+
                                                                         v
                                                          users.txt   messages.txt
```

Clients never talk to each other directly. Every message goes through the server.

## Protocol (client ↔ server)

Every message is **one line of text** ending in `\n`. The first word is the type. The message text always comes last, so it may contain spaces.

| Client → Server | Server → Client |
|---|---|
| `LOGIN <user>` | `OK <text>`: success |
| `SEND <user> <text>` | `ERR <text>`: error |
| `GET <user>` | `INFO <text>`: information line |
| `DELETE <user>` | `MSG <sender> <text>`: chat message |
| `LIST` | `SHUTDOWN <text>`: server is stopping |
| `QUIT` | |

Here is what happens when alice types `sendmessage bob hi there`:

1. alice's client sends `SEND bob hi there`.
2. The server sends `MSG alice hi there` to bob, and `OK Message delivered to bob.` to alice.
3. bob's screen shows `Message from alice: hi there`.

## Storage format

`messages.txt` holds one message per line, in the form `from|to|unread|text`, for example `alice|bob|1|are you there?`.

- `unread=1` means the receiver was offline. The message is shown at their next login and then set to `0`.
- Only the first three `|` are separators, so a `|` inside the message text is safe.
- The whole file is loaded into memory at startup. Every change rewrites it: the server writes a temp file, then uses `rename()` to replace the old one, so a crash during a write leaves the old file intact.

## Threads and synchronization

**Server:** the main thread runs `select()` + `accept()`. Each client gets its own thread, so a server with 5 clients has 6 threads.

**Client:** the main thread reads the keyboard and sends commands. The receiver thread prints whatever the server sends.

| Mutex | File | Protects |
|---|---|---|
| `storageMutex` | storage.cpp | the in-memory message list and `messages.txt` |
| `onlineMutex` | commands.cpp | the map of online users (username → socket) |
| `sendMutex` | commands.cpp | writing to client sockets, so two threads can't interleave bytes |
| `logMutex` | commands.cpp | the server console |
| `connMutex` | server.cpp | the set of open sockets, used at shutdown |
| `printMutex` | client.cpp | the client screen (shared by both client threads) |

**How deadlock is avoided:**

- A thread never holds `storageMutex`, `onlineMutex` and `connMutex` together. It copies what it needs, unlocks, and only then takes the next lock.
- `sendMutex` and `logMutex` are only ever taken *last*, and no other lock is taken while holding them.
- At shutdown, the main thread releases `connMutex` *before* it `join()`s the client threads. Each exiting thread needs `connMutex` to remove itself, so joining while holding that lock would deadlock.

## OS concepts used

| Concept | Where |
|---|---|
| Processes | the server and each client are separate processes |
| Threads | `std::thread` per client (server.cpp); receiver thread (client.cpp) |
| Synchronization | `std::mutex` + `lock_guard` (table above) |
| IPC | TCP sockets (`socket`, `bind`, `listen`, `accept`, `connect`, `send`, `recv`) |
| I/O multiplexing | `select()` in the server waits on the listening socket and the keyboard together |
| File system | `users.txt`, `messages.txt`; atomic save with `rename()` |
| Signals | `SIGINT`/`SIGTERM` → graceful shutdown with broadcast; `SIGPIPE` ignored |

## Testing

`make test` runs 50 checks in `tests.cpp` with no test framework:

1. **String helpers:** `trim()`, `splitFirstWord()`.
2. **File format:** `formatMessage()` / `parseMessage()`, including a `|` inside the text.
3. **Storage:** saving, history in both directions, unread delivery, persistence after a reload, deletion.
4. **Commands:** login, duplicate and unknown logins, offline and live delivery, history, delete, user list, errors. These use `socketpair()`, so no network is needed.
5. **Concurrency:** 5 threads save 500 messages at once, and exactly 500 are stored. 5 threads log in as the same user at once, and exactly 1 succeeds.

End-to-end behaviour (server plus 6 real clients) is covered by the demo script in [USAGE.md](USAGE.md).

## Known limitations and likely questions

- **One global `sendMutex`.** It is simpler than one lock per client. The cost is that if one client stops reading and its socket buffer fills up, other sends wait behind it. Per-client locks would fix this.
- **Small timing window in SEND.** We look up the receiver's socket, release `onlineMutex`, then send. If the receiver disconnects in that instant, the live send fails. The message is still saved, so it appears in `getmessages`.
- **Lines over 4096 characters.** These are treated as a broken connection (`MAX_LINE` in `common.h`), so a huge message disconnects the sender.
- **Save failures are silent.** If `messages.txt` can't be written (for example, no permission), messages stay in memory only and no error is shown.
- **`users.txt` is read once at startup.** Adding a user requires restarting the server.
- **Why the client uses `_exit()` instead of `exit()`.** In testing, the client froze after "Server shutting down..." until Enter was pressed. The main thread is blocked in `getline()` and holds the stdin lock. `exit()` tries to clean up stdin, so it waits for that lock. `_exit()` skips the cleanup. See `endProcess()` in client.cpp.
- **Why `select()` with a timeout.** A plain `accept()` blocks forever and would never notice Ctrl+C. `select()` wakes up at least once a second to check the stop flag. It also watches the keyboard for the `quit` command.
- **Why the signal handler only sets a flag.** A handler can run in the middle of any instruction, even while a mutex is held. Locking or sending inside it could deadlock, so the main loop does the real work instead.
- **Whole-file rewrite on every change.** This is fine for a demo. It would be too slow for millions of messages; SQLite or append-only logs would scale better.

## How to add a command

1. `client.cpp`: add an `else if (command == "newcmd")` branch in `main()` that sends a protocol line, e.g. `NEWCMD`.
2. `commands.cpp`: add an `else if (command == "NEWCMD")` branch in `handleCommand()` that replies with `OK`, `INFO` or `ERR`.

The client prints `OK`/`INFO`/`ERR` replies automatically.
