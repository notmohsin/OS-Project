# Multi-User Client-Server Messaging (OS Group Project)

This is a small chat system in C++ for Linux. It has one **server** process and many **client** processes, which talk over TCP sockets. Users can:

- log in by name
- see who is online
- send messages, which arrive in real time, or at the next login if the receiver is offline
- read and delete their message history

The server stores all messages in a text file, so history survives a server restart.

> **How to run it:** see **[USAGE.md](USAGE.md)**. It covers building, starting the server, every client command, running on several machines, the demo script and troubleshooting.
>
> **How the code works:** see **[guide.pdf](guide.pdf)** (LaTeX source in [guide/](guide/), rebuild with `make guide`). It explains the OS concepts the project demonstrates, walks through every function line by line, proves the locking is deadlock-free, traces each scenario step by step, and ends with practice modifications and likely examiner questions.

## Quick start

```bash
make            # build ./server and ./client
make test       # run the unit tests (expect: 55 passed, 0 failed)
./server        # terminal 1 - stop with Ctrl+C or by typing: quit
./client        # terminal 2, 3, ... then type: connect 127.0.0.1 alice
```

## Design goals

The code is deliberately small, so that every member of the group can explain any part of it and change it on the spot:

- About 700 lines of program code plus about 270 lines of tests (not counting comments and blank lines). Roughly a third of all lines are comments.
- It uses only basic C++: `string`, `vector`, `map`, `thread`, `mutex`, `shared_ptr`.
- It needs no external libraries. Storage is plain text files.
- Every command is handled by one `if / else if` chain, so a change always goes in a predictable place.

## Files

| File | Rubric area | What it does | Owner |
|---|---|---|---|
| `common.h` | Networking | Port, protocol description, `sendLine()` / `recvLine()`, string helpers | |
| `server.cpp` | Threading + signals | Listening socket, `select()` loop, one thread per client, Ctrl+C shutdown | |
| `commands.h/.cpp` | Command handling | LOGIN / SEND / GET / DELETE / LIST / QUIT, online-users list, `Connection` (one per client socket) | |
| `storage.h/.cpp` | Database | `users.txt` + `messages.txt` flat-file storage | |
| `client.cpp` | Client | CLI loop + receiver thread for real-time messages | |
| `tests.cpp` | Unit tests | 55 checks: helpers, storage, commands, concurrency, stuck client, login races | |
| `users.txt` | Configuration | The list of users who are allowed to log in | |
| `Makefile` | Build | `make`, `make test`, `make guide`, `make clean` | |
| `guide.pdf`, `guide/` | Documentation | The full code guide and its LaTeX source | |

## Architecture

```
  CLIENT PROCESS (one per user)                  SERVER PROCESS (one)
 +------------------------------+          +--------------------------------------------+
 |  main thread                 |          |  main thread                               |
 |   reads keyboard, sends      |  TCP     |   select() on listen socket + keyboard     |
 |   SEND/GET/DELETE/LIST/QUIT -+--------->|   accept() -> starts a clientThread        |
 |                              |  port    |   joins finished threads every loop        |
 |                              |          |   Ctrl+C -> broadcast SHUTDOWN, join all   |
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
- The whole file is loaded into memory at startup.
- A new message is **appended** to the end of the file (one short write, opened with `O_APPEND`).
- Changing old messages (delete, mark as read) **rewrites** the file: the server writes a temp file, then uses `rename()` to replace the old one, so a crash during a write leaves the old file intact.
- At startup the file is rewritten once, which also drops a half-written last line if the server was killed mid-append.

## Threads and synchronization

**Server:** the main thread runs `select()` + `accept()`. Each client gets its own thread, so a server with 5 clients has 6 threads.

**Client:** the main thread reads the keyboard and sends commands. The receiver thread prints whatever the server sends.

| Mutex | File | Protects |
|---|---|---|
| `storageMutex` | storage.cpp | the in-memory message list and `messages.txt` |
| `onlineMutex` | commands.cpp | the map of online users (username → connection) |
| `Connection::writeMutex` | commands.h | writing to **one** client socket, so two threads can't interleave bytes. One per client, so a slow client only delays writes to itself |
| `logMutex` | commands.cpp | the server console |
| `connMutex` | server.cpp | the set of open connections, used at shutdown |
| `finishedMutex` | server.cpp | the list of finished client threads waiting to be joined |
| `printMutex` | client.cpp | the client screen (shared by both client threads) |

**How deadlock is avoided: a fixed lock order.** When a thread needs several locks it takes them in this order, and never goes back up the list:

1. one connection's `writeMutex` (only `handleLogin` holds it while taking other locks)
2. `onlineMutex`
3. `storageMutex`
4. `logMutex`

A thread also never holds two connections' `writeMutex` at once. `connMutex` and `finishedMutex` are always taken on their own. A deadlock needs a cycle of threads each waiting for a lock the next one holds, and with a fixed order no such cycle can form.

At shutdown, the main thread copies the connection list and releases `connMutex` *before* sending and before it `join()`s the client threads. Each exiting thread needs `connMutex` to remove itself, so joining while holding that lock would deadlock.

## OS concepts used

| Concept | Where |
|---|---|
| Processes | the server and each client are separate processes |
| Threads | `std::thread` per client (server.cpp); receiver thread (client.cpp); finished threads are reaped with `join()`, like `waitpid()` reaps zombie processes |
| Synchronization | `std::mutex` + `lock_guard` (table above); a fixed lock order prevents deadlock; `shared_ptr` reference counting keeps a socket open while any thread still uses it |
| IPC | TCP sockets (`socket`, `bind`, `listen`, `accept`, `connect`, `send`, `recv`) |
| I/O multiplexing | `select()` in the server waits on the listening socket and the keyboard together |
| I/O timeouts | `SO_SNDTIMEO` stops one client that never reads from blocking the server forever |
| File system | `users.txt`, `messages.txt`; `O_APPEND` for new messages; atomic save with `rename()` |
| Signals | `sigaction` for `SIGINT`/`SIGTERM` → graceful shutdown with broadcast; client threads block these signals with `pthread_sigmask`, so they always reach the main thread; `SIGPIPE` ignored |

## Testing

`make test` runs 55 checks in `tests.cpp` with no test framework:

1. **String helpers:** `trim()`, `splitFirstWord()`.
2. **File format:** `formatMessage()` / `parseMessage()`, including a `|` inside the text.
3. **Storage:** saving, history in both directions, unread delivery, persistence after a reload, deletion.
4. **Commands:** login, duplicate and unknown logins, offline and live delivery, history, delete, user list, errors. These use `socketpair()`, so no network is needed.
5. **Concurrency:** 5 threads save 500 messages at once, and exactly 500 are stored. 5 threads log in as the same user at once, and exactly 1 succeeds.
6. **Stuck client:** a client that never reads is flooded. Other clients still get replies at once, the sender gives up after the send timeout, and the stuck client is disconnected.
7. **Login races:** 200 times, bob logs in at the same moment alice sends him a message. Every time, the welcome line comes first and the message arrives exactly once.

End-to-end behaviour (server plus 6 real clients) is covered by the demo script in [USAGE.md](USAGE.md).

## Known limitations and likely questions

- **A client that stops reading is disconnected.** If the server has data for a client and cannot send any of it for 2 seconds (`SEND_TIMEOUT_MS`), it drops that client. A short pause (Ctrl+Z for a moment) is fine, because the socket buffers absorb hundreds of kilobytes first.
- **`onlineMutex` is held during a disk append.** SEND looks up the receiver and saves the message under one lock, so a login can't slip in between. The cost is that logins and `getuserlist` wait for that short write.
- **Lines over 4096 characters.** These are treated as a broken connection (`MAX_LINE` in `common.h`), so a huge message disconnects the sender.
- **Save failures are silent.** If `messages.txt` can't be written (for example, no permission), messages stay in memory only and no error is shown.
- **`users.txt` is read once at startup.** Adding a user requires restarting the server.
- **Why the client uses `_exit()` instead of `exit()`.** In testing, the client froze after "Server shutting down..." until Enter was pressed. The main thread is blocked in `getline()` and holds the stdin lock. `exit()` tries to clean up stdin, so it waits for that lock. `_exit()` skips the cleanup. See `endProcess()` in client.cpp.
- **Why `select()` with a timeout.** A plain `accept()` blocks forever and would never notice Ctrl+C. `select()` wakes up at least once a second to check the stop flag. It also watches the keyboard for the `quit` command.
- **Why the signal handler only sets a flag.** A handler can run in the middle of any instruction, even while a mutex is held. Locking or sending inside it could deadlock, so the main loop does the real work instead.
- **Whole-file rewrite on delete and mark-as-read.** New messages are appended, but deleting or marking messages as read rewrites the file. This is fine for a demo. It would be too slow for millions of messages; SQLite would scale better.
- **No `fsync()`.** A saved message is in the kernel's page cache, so it survives the server crashing, but a power cut in the next few seconds could lose it.

## How to add a command

1. `client.cpp`: add an `else if (command == "newcmd")` branch in `main()` that sends a protocol line, e.g. `NEWCMD`.
2. `commands.cpp`: add an `else if (command == "NEWCMD")` branch in `handleCommand()` that replies with `OK`, `INFO` or `ERR`.

The client prints `OK`/`INFO`/`ERR` replies automatically.
