# Code Guide: How Every Part Works

> **Study guide for the group.** It explains every function, every lock and every step, so each of us can explain and modify any part of the code during the demo.
>
> Read it with the code open beside it. Functions are referred to **by name, not line number**, because line numbers change as soon as you edit.

## Contents

1. [The big picture](#1-the-big-picture)
2. [Who calls what](#2-who-calls-what)
3. [All shared data and the locks protecting it](#3-all-shared-data-and-the-locks-protecting-it)
4. [common.h: networking helpers](#4-commonh--networking-helpers)
5. [storage.h / storage.cpp: the database](#5-storageh--storagecpp--the-database)
6. [commands.h / commands.cpp: command handling](#6-commandsh--commandscpp--command-handling)
7. [server.cpp: sockets, threads, signals](#7-servercpp--sockets-threads-signals)
8. [client.cpp: the client](#8-clientcpp--the-client)
9. [tests.cpp: unit tests](#9-testscpp--unit-tests)
10. [Makefile](#10-makefile)
11. [End-to-end traces: what happens, step by step](#11-end-to-end-traces)
12. [System call cheat sheet](#12-system-call-cheat-sheet)
13. [C++ features cheat sheet](#13-c-features-cheat-sheet)
14. [Practice modifications (tested)](#14-practice-modifications-tested)
15. [Likely examiner questions and answers](#15-likely-examiner-questions-and-answers)
16. [Known limitations (be honest about these)](#16-known-limitations)

---

## 1. The big picture

There are **two programs**:

- **`server`**: one copy runs. It owns all the data, meaning the list of valid users, all messages and who is online.
- **`client`**: one copy per user. It is just a keyboard and a screen. It stores nothing.

They talk over a **TCP socket** on port **5555** using a **text protocol**. Every message is one line, and the first word says what it is, as in `SEND bob hi`.

**Threads:**

- **Server:** 1 main thread plus 1 thread per connected client. With 5 clients, that's 6 threads.
  - The main thread only accepts new connections and watches for shutdown.
  - Each client thread reads that client's commands and answers them.
- **Client:** 2 threads.
  - The main thread reads the keyboard.
  - The receiver thread prints whatever the server sends. Without it, incoming messages couldn't appear while you sit at the prompt.

**Data:**

- `users.txt` is read once at startup.
- `messages.txt` is loaded into memory at startup and **rewritten completely after every change**.
- The list of online users exists only in memory (a `std::map`).

**Synchronization:** all client threads share the online list, the message list and the sockets, so each of these is protected by a **mutex**.

---

## 2. Who calls what

```
SERVER                                              CLIENT
------                                              ------
main()  [server.cpp]                                main()  [client.cpp]
 |- initStorage()            [storage]               |- connectAndLogin()
 |- select() / accept() loop                         |    |- sendLine("LOGIN x"), recvLine()
 |- std::thread(clientThread)  --- one per client    |- std::thread(receiverThread) -> detach
 |- on stop: sendTo("SHUTDOWN"), shutdown(), join()  |- loop: getline -> sendLine("SEND ..." etc.)
                                                     
clientThread()  [server.cpp]                        receiverThread()  [client.cpp]
 |- recvLine()  -> "LOGIN alice"                     |- loop: recvLine()
 |- handleLogin()            [commands]              |    |- MSG      -> printLine("Message from ...")
 |    |- isValidUser()       [storage]               |    |- SHUTDOWN -> print, endProcess()
 |    |- (onlineUsers insert)                        |    |- ERR      -> printLine("Error: ...")
 |    |- takeUnreadMessages()[storage]               |    |- OK/INFO  -> printLine(text)
 |    |- sendTo()                                    |- connection lost -> endProcess()
 |- loop: recvLine() -> handleCommand() [commands]
 |    |- SEND   -> isValidUser, saveMessage, sendTo(receiver), sendTo(me)
 |    |- GET    -> isValidUser, getConversation, sendTo
 |    |- DELETE -> isValidUser, deleteConversation, sendTo
 |    |- LIST   -> getOnlineUsers, sendTo
 |    |- QUIT   -> sendTo("OK Goodbye!"), return false
 |- logoutUser()             [commands]
 |- close(fd)
```

`sendTo()` (commands.cpp) is the **only** way the server writes to a socket. It locks `sendMutex`, then calls `sendLine()` (common.h).

---

## 3. All shared data and the locks protecting it

| Variable | Type | File | Protected by | Who uses it |
|---|---|---|---|---|
| `validUsers` | `vector<string>` | storage.cpp | **nothing**, because it is read-only after `initStorage()` | every thread (reads only) |
| `messages` | `vector<Message>` | storage.cpp | `storageMutex` | every client thread |
| `messagesPath` | `string` | storage.cpp | set once in `initStorage()` | `writeAllToDisk()` |
| `messages.txt` | file on disk | storage.cpp | `storageMutex` | `writeAllToDisk()` |
| `onlineUsers` | `map<string,int>` | commands.cpp | `onlineMutex` | every client thread, plus main (`users` command) |
| client sockets (writing) | `int` fds | commands.cpp | `sendMutex` | every client thread, plus main (shutdown) |
| `std::cout` (server) | stream | commands.cpp | `logMutex` | every thread |
| `connections` | `set<int>` | server.cpp | `connMutex` | main thread, plus every client thread on exit |
| `stopRequested` | `volatile sig_atomic_t` | server.cpp | no lock, because it's a flag written by the signal handler | main thread |
| `printMutex` | `mutex` | client.cpp | (it *is* the lock) | both client threads |
| `quitting` | `atomic<bool>` | client.cpp | atomic, so no lock is needed | both client threads |

### The lock rules, which are why the program can't deadlock

A **deadlock** happens when thread 1 holds lock A and waits for lock B, while thread 2 holds lock B and waits for lock A. Our code prevents that in three ways:

1. **The three "big" locks are never held at the same time.** These are `storageMutex`, `onlineMutex` and `connMutex`. For example, the `SEND` branch copies the receiver's fd out of `onlineUsers`, **unlocks**, and only then calls `saveMessage()`, which locks `storageMutex`.
2. **`sendMutex` and `logMutex` are "leaf" locks.** They may be taken while holding a big lock (shutdown holds `connMutex`, then calls `sendTo`). But while holding a leaf lock, the code never tries to take any other lock, so no waiting cycle can form.
3. **The main thread never waits for a thread while holding a lock that thread needs.** At shutdown, `connMutex` is released *before* `join()`. That matters because every exiting client thread must lock `connMutex` to remove itself from `connections`.

---

## 4. common.h: networking helpers

This header is included by **both** the server and the client. Its functions are `inline`, which lets a function be defined in a header that several `.cpp` files include without causing "multiple definition" linker errors.

The header comment also documents the **protocol** table.

### Constants

```cpp
const int PORT = 5555;
const size_t MAX_LINE = 4096;
```

- `PORT` is the TCP port. The server `bind()`s to it and the client `connect()`s to it. **If you change it, rebuild both programs on every machine.**
- `MAX_LINE` is the longest line `recvLine()` accepts. A longer line is treated as a broken connection, which protects the server from someone sending endless data with no newline.

### `bool sendLine(int fd, const std::string& text)`

| | |
|---|---|
| **Purpose** | Send `text` plus `'\n'` on socket `fd`, making sure *all* bytes are sent |
| **Parameters** | `fd`: socket file descriptor. `text`: the line, without `'\n'` |
| **Returns** | `true` if everything was sent, `false` if the connection is broken |
| **Called by** | `sendTo()` (server); client `main()` and `connectAndLogin()`; tests |
| **System calls** | `send()` |
| **Locks** | none. **Not** safe for two threads on the same fd, which is why the server wraps it in `sendTo()` |

**Step by step:**

1. Build `data = text + "\n"`.
2. `sent = 0`. While `sent < data.size()`:
   - Call `send(fd, data.c_str() + sent, data.size() - sent, MSG_NOSIGNAL)`.
     - The pointer arithmetic `data.c_str() + sent` means "start from the first byte not sent yet".
   - If it returns `-1` and `errno == EINTR`, a signal interrupted the call. Just try again (`continue`).
   - If it returns `<= 0`, the connection is dead, so return `false`.
   - Otherwise add the number of bytes sent to `sent`.
3. Return `true`.

**Why the loop?** `send()` may send fewer bytes than asked, for example when the kernel's socket buffer is nearly full. A single call would sometimes lose the end of a message.

**Why `MSG_NOSIGNAL`?** If the other side has closed the connection, a normal `send()` raises **SIGPIPE**, whose default action **kills the process**. One client crashing would then crash the whole server. With this flag, `send()` returns `-1` instead. The server *also* ignores SIGPIPE in `main()` as a second safety net.

### `bool recvLine(int fd, std::string& line)`

| | |
|---|---|
| **Purpose** | Read exactly one line from socket `fd` (up to the `'\n'`) |
| **Parameters** | `fd`: socket. `line`: output, filled with the line *without* `'\n'` |
| **Returns** | `true` if a complete line was read. `false` if the connection closed, an error happened, or the line was too long |
| **Called by** | `clientThread()` (server), `receiverThread()` and `connectAndLogin()` (client), tests |
| **System calls** | `recv()` |
| **Locks** | none. Only one thread ever reads a given socket |

**Step by step:**

1. `line.clear()`.
2. Loop forever:
   - `recv(fd, &c, 1, 0)` reads **one byte** into `c`. It **blocks**, meaning the thread sleeps, until a byte arrives.
   - `-1` with `EINTR` means it was interrupted by a signal, so retry.
   - `0` means the other side closed the connection. `-1` means an error. Both return `false`.
   - If `c == '\n'`, the line is complete, so return `true`.
   - If `c == '\r'`, skip it. This is so text sent from Windows tools (which end lines with `\r\n`) still works.
   - Otherwise append `c` to `line`.
   - If `line.size() > MAX_LINE`, return `false`.

**Why one byte at a time?** TCP is a **byte stream**, not a list of messages. One `recv()` of 1000 bytes might return half a line, or two and a half lines. Reading byte by byte until `'\n'` is the simplest correct way to cut the stream back into lines. It costs one system call per byte, which is irrelevant for short chat messages.

**Important consequences:**

- If the connection closes in the middle of a line, that partial line is thrown away.
- A command longer than 4096 characters makes `recvLine` return `false`. The server thread then treats it as a disconnect: it logs the user out and closes the socket, and the client prints "Lost connection to the server."

### `std::string trim(const std::string& s)`

This removes spaces, tabs, `\r` and `\n` from both ends.

- `find_first_not_of(" \t\r\n")` finds the first real character. If there is none (`npos`), it returns `""`.
- `find_last_not_of(...)` finds the last real character.
- It returns the `substr` between them.

Examples: `trim("  hi \r\n") == "hi"` and `trim("    ") == ""`.

It is used by `splitFirstWord()`, `initStorage()` (cleaning `users.txt` lines) and the server keyboard commands.

### `void splitFirstWord(const std::string& text, std::string& first, std::string& rest)`

This is **the parser for everything**. It splits off the first word:

```
"SEND bob hi there"   -> first = "SEND",  rest = "bob hi there"
"bob hi there"        -> first = "bob",   rest = "hi there"
"LIST"                -> first = "LIST",  rest = ""
"  getmessages   bob" -> first = "getmessages", rest = "bob"
```

**Step by step:**

1. `t = trim(text)`.
2. Find the first space.
3. If there is no space, `first = t` and `rest = ""`.
4. Otherwise, `first` is everything before the space, and `rest` is `trim(everything after it)`.

The outputs are passed **by reference** (`std::string& first`), so the function writes straight into the caller's variables. That is how it "returns" two strings.

Notes:

- It only splits on the space character, not on tabs.
- Spaces *inside* `rest` are preserved: `"bob   hello"` stays as typed. Leading and trailing spaces of `rest` are removed.
- Calling it twice is how a three-part command is parsed: `SEND` → `bob` → `hi there`.

---

## 5. storage.h / storage.cpp: the database

### `struct Message`

```cpp
struct Message {
    std::string from;   // sender
    std::string to;     // receiver
    bool unread;        // true = receiver hasn't seen it (was offline when sent)
    std::string text;   // the message
};
```

A `struct` is just a group of named fields. All fields are public.

### File-level shared data (in storage.cpp)

```cpp
static std::vector<std::string> validUsers;   // from users.txt
static std::vector<Message> messages;         // every message, oldest first
static std::string messagesPath;              // "messages.txt"
static std::mutex storageMutex;               // protects messages + the file
```

`static` at file level means **visible only inside storage.cpp**. Other files can't touch these variables directly and must go through the functions. That is how the code makes sure every access goes through the mutex.

### File format

There is one message per line: `from|to|unread|text`. Examples:

```
alice|bob|1|are you there?
bob|alice|0|yes | I am here        <- a '|' inside the text is fine
```

### `std::string formatMessage(const Message& m)`

This turns a `Message` into one file line: `from + "|" + to + "|" + ("1" or "0") + "|" + text`.

- `(m.unread ? "1" : "0")` is the **ternary operator**: if `unread` is true use `"1"`, else `"0"`.
- It touches no shared data, so it is a "pure" function and easy to unit-test.
- No escaping is needed. The text can't contain `'\n'` because it came from a single protocol line. Usernames come from `users.txt` and must not contain `|`.

### `bool parseMessage(const std::string& line, Message& m)`

This turns one file line back into a `Message`. It returns `false` for a malformed line, which `initStorage()` then skips.

**Step by step:**

1. Find the 1st `|` (`p1`), then the 2nd starting after `p1` (`p2`), then the 3rd starting after `p2` (`p3`). If any is missing, return `false`.
2. `flag` is the text between `p2` and `p3`. It must be exactly `"0"` or `"1"`, or the function returns `false`.
3. `from` is `[0, p1)`, `to` is between `p1` and `p2`, `unread = (flag == "1")`, and `text` is everything after `p3`.
4. Return `true` only if `from` and `to` are non-empty.

**Why "only the first three `|`"?** The text is the *last* field and is taken as "everything after the 3rd `|`". So a `|` inside the message can never be mistaken for a separator. The test `parseMessage reverses formatMessage (pipe in text is safe)` checks this.

### `static void writeAllToDisk()`

**The caller must already hold `storageMutex`.** This function does not lock it, because all its callers already have.

**Step by step:**

1. Open `"messages.txt.tmp"` for writing with `std::ofstream`. If that fails, **return silently**: the data stays in memory, and no error is shown.
2. Write every message with `formatMessage()` plus `"\n"`.
3. Close the file.
4. `std::rename("messages.txt.tmp", "messages.txt")`.

**Why write a temp file and then rename?** `rename()` on Linux is **atomic**: other programs see either the old file or the new one, never half of each. If the server crashes in the middle of step 2, the real `messages.txt` is untouched.

**Limitations to admit if asked:**

- Failures are silent. The return value of `rename()` is not checked.
- There is no `fsync()`. The data is safe if our *process* crashes, because the OS still holds it. A sudden power cut could lose the last few writes, because the OS may not have written them to the disk yet.
- The whole file is rewritten on every change, which is O(number of messages). That is fine for a demo, but too slow for millions of messages.

### `static bool isBetween(const Message& m, const std::string& a, const std::string& b)`

This returns true if the message went from a to b, **or** from b to a. It is used by `getConversation()` and `deleteConversation()`, so both work in both directions.

### `bool initStorage(const std::string& usersFile, const std::string& messagesFile)`

| | |
|---|---|
| **Called by** | server `main()` once at startup, **before any threads exist**; tests (several times) |
| **Returns** | `false` if `usersFile` can't be opened **or** contains no names |
| **Locks** | `storageMutex` (not strictly needed at startup, but harmless, and it keeps the tests safe) |

**Step by step:**

1. Lock. Clear `validUsers` and `messages`. This is so the tests can call it again for a fresh state.
2. Remember `messagesPath`.
3. Open `usersFile`. If that fails, return `false`.
4. For each line: `trim` it, and skip it if it is empty or starts with `#`. Otherwise `push_back` it into `validUsers`.
5. Open `messagesFile`. If it doesn't exist (first run), the `ifstream` is in a failed state and the loop simply doesn't run. That's fine.
6. For each line: `parseMessage`. Good lines go into `messages`; bad lines are skipped silently.
7. Return `!validUsers.empty()`.

**Note:** if `users.txt` exists but is empty, the server says "could not read users.txt". The message is slightly misleading, but the fix is the same: add names.

### `bool isValidUser(const std::string& name)`

This is a linear search with `std::find` over `validUsers`.

**No lock.** `validUsers` is written only in `initStorage()`, before any client thread exists, and is only read afterwards. Many threads reading the same data with no writer is safe.

### `void saveMessage(const std::string& from, const std::string& to, const std::string& text, bool unread)`

1. Lock `storageMutex`.
2. Build a `Message`, `push_back` it onto `messages`, and call `writeAllToDisk()`.
3. The lock is released automatically when the function returns (`lock_guard`).

It is called by the `SEND` branch, with `unread=false` if the receiver is online and `true` if offline.

### `std::vector<Message> getConversation(const std::string& a, const std::string& b)`

1. Lock.
2. Copy every message for which `isBetween(m, a, b)` is true into `result`.
3. Return `result`.

**Why return a copy, not a reference?** Once the function returns, the lock is released, and another thread may change `messages` right away. A reference into `messages` could then point at moved or deleted memory. A copy belongs only to the caller.

### `int deleteConversation(const std::string& a, const std::string& b)`

1. Lock.
2. Build a new vector `kept` with every message that is **not** between a and b, counting the ones skipped.
3. `messages = kept`.
4. Call `writeAllToDisk()` **only if** something was deleted.
5. Return the count.

**Note:** history is shared. If alice deletes her conversation with bob, it is gone for bob too. The spec says "deletes all messages to/from <user> from the server-side database".

### `std::vector<Message> takeUnreadMessages(const std::string& user)`

1. Lock.
2. Loop over `messages` **by reference** (`for (Message& m : messages)`). Without the `&` we would modify a copy and nothing would change.
3. For each message with `m.to == user && m.unread`, copy it into `result` and set `m.unread = false`.
4. If any were found, `writeAllToDisk()`.
5. Return `result`.

**Why do "find" and "mark read" under one lock?** If they were two separate locked steps, two threads could both find the same unread message before either marked it, and it would be shown twice. Doing both under one lock makes the operation **atomic**.

It is called by `handleLogin()`.

---

## 6. commands.h / commands.cpp: command handling

### File-level shared data

```cpp
static std::map<std::string, int> onlineUsers;   // username -> socket fd
static std::mutex onlineMutex;                   // protects onlineUsers
static std::mutex sendMutex;                     // serializes ALL socket writes
static std::mutex logMutex;                      // serializes server console output
```

`std::map` keeps its keys **sorted**, so the user list comes out in alphabetical order for free.

### `void logEvent(const std::string& text)`

This locks `logMutex` and prints `"[server] " + text` followed by `std::endl` (newline plus flush).

Without the lock, two threads printing at once could produce a mixed line like `[server] alice co[server] bob connectednnected`.

It is called from almost everywhere on the server.

### `bool sendTo(int fd, const std::string& line)`

This locks `sendMutex` and calls `sendLine(fd, line)`. **Every server write goes through here.**

**Why?** If alice and carol both message bob at the same moment, two threads write to bob's socket at once. `sendLine` may need several `send()` calls for one line, so without the lock the bytes could interleave and bob would get garbage.

**Why one global lock instead of one per client?** It is simpler, and our messages are tiny. The downside: if one client stops reading and its socket buffer fills up, `send()` blocks while holding the lock, and every other send waits behind it.

### `std::vector<std::string> getOnlineUsers()`

This locks `onlineMutex`, copies every key (username) of `onlineUsers` into a vector, and returns it. The list is already sorted.

It is used by the `LIST` command, the server's `users` keyboard command and the tests.

### `void logoutUser(const std::string& username)`

1. In an inner `{ }` block, lock `onlineMutex` and `erase(username)`.
2. The block ends, so the lock is released.
3. Then `logEvent(username + " disconnected")`.

The inner block exists only to release the lock *before* logging, which keeps locks held for as short a time as possible.

It is called by `clientThread()` whenever a logged-in client leaves for any reason (QUIT, crash or network drop), and by the tests.

### `bool handleLogin(int fd, const std::string& username)`

| | |
|---|---|
| **Called by** | `clientThread()` when the first line is `LOGIN <name>`; tests |
| **Returns** | `true` if logged in. `false` if rejected, after which `clientThread` closes the connection |
| **Locks** | `onlineMutex` briefly; `takeUnreadMessages` locks `storageMutex` separately |

**Step by step, with the exact replies:**

1. **Bad format.** If the name is empty or contains a space, reply `ERR Invalid username.` and return `false`.
2. **Unknown user.** If `!isValidUser(username)`, reply `ERR Unknown user '<name>'. Access denied.`, log `Rejected login for unknown user '<name>'`, and return `false`.
3. **Duplicate check, which is the important synchronization part.** Inside one locked block:
   ```cpp
   alreadyOnline = (onlineUsers.count(username) > 0);
   if (!alreadyOnline) onlineUsers[username] = fd;
   ```
   Check **and** insert happen under the **same** lock. If two clients log in as "alice" at the same instant, one of them gets the lock first and inserts. The other then sees `alreadyOnline == true`. This is a classic **check-then-act** race, and the lock prevents it. The test `5 simultaneous logins as carol -> exactly 1 succeeds` proves it.
4. If `alreadyOnline`, reply `ERR User '<name>' is already logged in from another client.`, log `Rejected duplicate login for '<name>'`, and return `false`.
5. **Success.** Reply `OK Welcome, <name>! You are now connected.` and log `<name> connected`.
6. **Unread messages.** Call `takeUnreadMessages(username)`.
   - If there are none, reply `INFO No unread messages.`
   - Otherwise reply `INFO You have N unread message(s):` and then one `MSG <from> <text>` per message. The client shows each one as `Message from <from>: <text>`, exactly like a live message.
7. Return `true`.

**Subtle point:** the user is added to `onlineUsers` (step 3) *before* the unread messages are sent (step 6). A live message arriving in that tiny window could therefore appear before the unread ones. That is harmless.

### `bool handleCommand(int fd, const std::string& me, const std::string& line)`

| | |
|---|---|
| **Parameters** | `fd`: this client's socket. `me`: this client's username. `line`: the raw protocol line |
| **Returns** | `false` only for `QUIT`, which tells `clientThread` to stop. `true` otherwise |
| **Called by** | `clientThread()` in its loop; tests |

First, `splitFirstWord(line, command, args)`. Then one `if / else if` chain:

#### `SEND <user> <text>`

1. `splitFirstWord(args, to, text)`.
2. If `to` or `text` is empty, reply `ERR Usage: sendmessage <user> <message>`.
3. Else if `!isValidUser(to)`, reply `ERR User '<to>' does not exist.`
4. Otherwise:
   1. Lock `onlineMutex`, look up `to` in `onlineUsers`, copy its fd into `toFd` (or leave it as `-1`), and **unlock**.
   2. If **online** (`toFd != -1`):
      - `saveMessage(me, to, text, false)`, stored as already read.
      - `sendTo(toFd, "MSG <me> <text>")`, which delivers it now.
      - `sendTo(fd, "OK Message delivered to <to>.")`
   3. If **offline**:
      - `saveMessage(me, to, text, true)`, stored as unread.
      - `sendTo(fd, "OK <to> is offline. Message will be delivered at their next login.")`
   4. Log `<me> -> <to>: <text>`.

Notes:

- The receiver's fd is copied out and the lock released *before* calling `saveMessage`. That is lock rule 1 (never hold `onlineMutex` and `storageMutex` together).
- **Race window:** if the receiver disconnects between the lookup and the `sendTo`, the live send fails silently. The message was saved as read, so it won't appear at their next login, but it *is* in `getmessages`.
- Sending to yourself works: `toFd == fd`, so you get both the `MSG` and the `OK`.

#### `GET <user>`

1. If `args` is empty, reply `ERR Usage: getmessages <user>`. (The client already checks this, so it only happens via `nc`.)
2. If the user is invalid, reply `ERR User '<user>' does not exist.`
3. `history = getConversation(me, args)`.
4. If it is empty, reply `INFO No messages with <user>.`
5. Otherwise reply:
   - `INFO --- N message(s) between <me> and <user> ---`
   - one `INFO <from> -> <to>: <text>` per message
   - `INFO --- end ---`

#### `DELETE <user>`

1. Check for usage and invalid-user errors, as in GET.
2. `count = deleteConversation(me, args)`.
3. Reply `OK Deleted N message(s) with <user>.` and log `<me> deleted N message(s) with <user>`.

#### `LIST`

1. `names = getOnlineUsers()`.
2. Join the names with `", "`.
3. Reply `INFO Online users (N): a, b, c`.

#### `QUIT`

Reply `OK Goodbye!` and return **`false`**.

#### Anything else

Reply `ERR Unknown command '<command>'.`

The client translates its own commands (`sendmessage` → `SEND`), so this only happens with a client/server mismatch or with `nc`.

---

## 7. server.cpp: sockets, threads, signals

### File-level data

```cpp
static volatile sig_atomic_t stopRequested = 0;
static std::set<int> connections;   // every open client socket, logged in or not
static std::mutex connMutex;
```

**`volatile sig_atomic_t`** is the type the C/C++ standard guarantees can be safely written from a signal handler and read by normal code.

- `volatile` tells the compiler "this can change behind your back, so re-read it every time".
- Without it, the compiler could optimise `while (!stopRequested)` into an infinite loop.

**Why track `connections` separately from `onlineUsers`?** A client can be connected but not logged in yet. Shutdown must notify and close *every* socket.

### `static void onSignal(int)`

This sets `stopRequested = 1` and does nothing else.

**Why so little?** A signal handler can run at **any** moment, even while the interrupted code holds a mutex or is halfway through `cout <<`. If the handler then tried to lock that mutex or print, it could deadlock or corrupt state. The only safe things to do are set a flag, or call the short list of "async-signal-safe" functions. The real shutdown work happens in `main()` once it notices the flag.

**Which thread runs it?** The kernel picks any thread. It doesn't matter, because the handler only sets a flag that `main` checks at least once per second.

### `static void clientThread(int fd)`

This function is the body of every client thread. `fd` is that client's socket.

**Step by step:**

1. `me = ""`. It stays empty until login succeeds.
2. **Login.** If `recvLine(fd, line)` succeeds:
   - `splitFirstWord(line, command, username)`.
   - If `command == "LOGIN"`, call `handleLogin(fd, username)`. If that returns true, set `me = username`.
   - Otherwise reply `ERR You must log in first.`
3. **Command loop.** Only if `me` is not empty:
   ```cpp
   while (recvLine(fd, line)) {
       if (!handleCommand(fd, me, line)) break;   // QUIT
   }
   logoutUser(me);
   ```
   `recvLine` returns `false` whenever the client goes away for any reason: `shutdown`, Ctrl+C, closing the terminal, `kill -9`, the network dropping, or the server calling `shutdown()` during shutdown. So `logoutUser` **always** runs, and nobody gets stuck in the online list.
4. **Cleanup.** Lock `connMutex`, `connections.erase(fd)`, unlock, then `close(fd)`.

**Why erase *before* close?** Once closed, the number `fd` can be reused by the kernel for a brand-new connection. If the dead fd were still in `connections`, shutdown could act on the wrong socket.

### `int main()` (server)

**1. Signals:**

```cpp
signal(SIGINT, onSignal);    // Ctrl+C
signal(SIGTERM, onSignal);   // kill <pid>
signal(SIGPIPE, SIG_IGN);    // writing to a dead socket must not kill us
```

On Linux, `signal()` installs the handler permanently and automatically restarts most blocking calls (like `recv`) after a signal. `select()` is never restarted; it returns `-1`/`EINTR`, which the loop handles.

**2. Storage.** `initStorage("users.txt", "messages.txt")`. If that fails, print `Error: could not read users.txt (run the server from the project folder)` and exit with code 1. The paths are relative, so the server must be started from the project folder.

**3. Listening socket:**

| Call | What it does |
|---|---|
| `socket(AF_INET, SOCK_STREAM, 0)` | Create a TCP/IPv4 socket and get back an fd |
| `setsockopt(..., SO_REUSEADDR, ...)` | Allow re-binding the port immediately after a restart. Without it, you get "Address already in use" for about a minute, because the old connections linger in TIME_WAIT |
| `sockaddr_in addr{}` | The address struct. `{}` zero-fills it |
| `addr.sin_addr.s_addr = htonl(INADDR_ANY)` | Listen on **all** network interfaces (Wi-Fi, ethernet, localhost) |
| `addr.sin_port = htons(PORT)` | The port, converted to **network byte order** (big-endian) |
| `bind(...)` | Attach the socket to that address and port. On failure: `perror("bind")`, e.g. "bind: Address already in use" |
| `listen(listenFd, 16)` | Mark it as a listening socket. 16 is the **backlog**: how many not-yet-accepted connections can queue up. It is *not* a limit on total clients |

**4. Main loop, `while (!stopRequested)`.** Each iteration:

1. **Build the fd set:**
   ```cpp
   FD_ZERO(&readSet);
   FD_SET(listenFd, &readSet);
   if (watchKeyboard) FD_SET(STDIN_FILENO, &readSet);
   ```
   `select()` **modifies** the set and the timeout, so both must be rebuilt every iteration. That is why they are declared inside the loop.
2. **Timeout = 1 second.**
3. **`select(listenFd + 1, &readSet, nullptr, nullptr, &timeout)`.** This sleeps until the listening socket has a new connection waiting, or the keyboard has input, or 1 second passes.
   - The first argument must be *highest fd + 1*. `listenFd` is always greater than `STDIN_FILENO` (0).
   - It returns `0` on timeout and `-1` on error/EINTR (Ctrl+C). In both cases, `continue`, so the loop re-checks `stopRequested`.
4. **Keyboard ready** (`FD_ISSET(STDIN_FILENO, ...)`). Read a line with `getline`:
   - EOF (stdin closed, e.g. `./server < /dev/null`): set `watchKeyboard = false`. Otherwise `select` would report stdin "ready" forever and the loop would spin at 100% CPU.
   - `quit`: set `stopRequested = 1`.
   - `users`: log `Online: alice bob ...`.
   - Anything else is ignored.
5. **New connection** (`FD_ISSET(listenFd, ...)`):
   - `accept()` returns a **new** socket for this client. `listenFd` keeps listening.
   - Log `New connection from <ip>`. `inet_ntoa` converts the binary IP to text. It returns a pointer to a static buffer, so it is *not* thread-safe, but only the main thread calls it.
   - Lock `connMutex` and insert the fd into `connections` **before** creating the thread. That way a shutdown happening at this exact moment still knows about the socket.
   - `threads.push_back(std::thread(clientThread, clientFd))` starts the thread, which immediately begins running `clientThread(clientFd)`.

**5. Graceful shutdown**, after the loop:

1. Log `Shutting down. Notifying all clients...`.
2. Lock `connMutex`. For every fd:
   - `sendTo(fd, "SHUTDOWN Server shutting down...")`
   - `shutdown(fd, SHUT_RDWR)`. This **wakes up** the client thread blocked in `recv()` on that socket: `recv` returns 0, so that thread runs its cleanup.
   - We use `shutdown()` and not `close()` because the client thread still owns the fd and will `close()` it itself. Closing it here would mean closing it twice.
3. Unlock `connMutex`. **This must happen before joining**, because each finishing thread needs `connMutex` (rule 3 in section 3).
4. `close(listenFd)`.
5. `join()` every thread, waiting for each one to finish. Threads that ended long ago return immediately.
6. Log `All clients disconnected. Messages are saved in messages.txt. Bye!` and return 0.

Nothing needs saving at shutdown, because every change was already written to disk when it happened.

**Note:** the `threads` vector keeps one `std::thread` object per connection ever made, until shutdown. That is a tiny memory cost and fine for a demo. A long-running server would `detach()` threads or clean up finished ones.

---

## 8. client.cpp: the client

### File-level data

```cpp
static std::mutex printMutex;              // both threads print to the screen
static std::atomic<bool> quitting(false);  // set when the user types "shutdown"
```

**`std::atomic<bool>`** can be safely read and written from different threads without a mutex.

**Why the socket needs no mutex here:** only the main thread **writes** to the socket, and only the receiver thread **reads** it. Reading and writing at the same time on one TCP socket is fine.

### `static void printLine(const std::string& text)`

This locks `printMutex` and prints `"\r" + text + "\n> "`, then flushes.

- **`\r`** (carriage return) moves the cursor to the start of the current line. The text then overwrites the `> ` prompt that was sitting there, instead of appearing as `> Message from bob: hi`.
- **`\n> `** prints the newline and redraws the prompt.
- If you were halfway through typing when a message arrived, your typed characters get visually pushed around, but what you typed is still in the input buffer. This is a known cosmetic limitation of simple terminal programs.

### `static void printPrompt()`

This locks `printMutex` and prints `"> "`.

### `static void endProcess()`

This calls `std::cout.flush()` and then `_exit(0)`. It is **only called by the receiver thread**.

**Why `_exit()` and not `exit()`?** We found this bug in testing:

- The main thread sits inside `getline(std::cin, ...)`. While it waits for the keyboard, the C library holds an internal **lock on stdin**.
- `exit()` runs cleanup that flushes and locks *all* stdio streams, including stdin.
- So `exit()` called from the receiver thread waited for the main thread's stdin lock, and the client froze after printing "Server shutting down..." until somebody pressed Enter.
- `_exit()` ends the process immediately, without that cleanup. We flush `cout` ourselves first, so nothing printed is lost.

The **main** thread's normal exits (`return 0` after `shutdown`, or `exit(1)` after a failed login) are fine. The main thread isn't blocked in `getline` at those moments.

### `static void printHelp()`

This prints the command list as one multi-line `printLine`.

### `static void receiverThread(int fd)`

This runs in the background from the moment login succeeds.

**Step by step:**

1. Loop `while (recvLine(fd, line))`:
   - `splitFirstWord(line, type, rest)`.
   - `MSG`: split `rest` into `sender` and `text`, then `printLine("Message from " + sender + ": " + text)`. This exact format is required by the spec.
   - `SHUTDOWN`: under `printMutex`, print `rest` (`Server shutting down...`) and then `Disconnected.`, then `endProcess()`.
   - `ERR`: `printLine("Error: " + rest)`.
   - Anything else (`OK`, `INFO`): `printLine(rest)`, which prints just the text without the type word.
2. When the loop ends, the connection is gone:
   - If `quitting` is true, the user typed `shutdown`, so the main thread is already exiting. Just `return`.
   - Otherwise the server crashed or the network died. Print `Lost connection to the server.` and call `endProcess()`.

**Why does the receiver end the process, not main?** The main thread is blocked in `getline()` waiting for the keyboard, and there is no simple way to interrupt it. So the thread that notices the disconnect ends everything.

### `static int connectAndLogin(std::string ip, const std::string& username)`

| | |
|---|---|
| **Returns** | the socket fd on success, or `-1` if the server couldn't be reached (the user can try again) |
| **Exits the program** | with `exit(1)` if the server **rejects** the login (unknown or duplicate user) |

**Step by step:**

1. If `ip == "localhost"`, use `"127.0.0.1"`. Other hostnames aren't supported, because `inet_pton` only understands numeric addresses.
2. Fill a `sockaddr_in` with `AF_INET` and `htons(PORT)`.
3. `inet_pton(AF_INET, ip, &addr.sin_addr)` converts the text IP to binary. If it fails, print `Invalid IP address: <ip>` and return `-1`.
4. `socket()` then `connect()`. If either fails, print `Could not connect to <ip>:5555 (is the server running? firewall?)`, close the socket if it was created, and return `-1`. `connect()` blocks. To a wrong IP behind a firewall that silently drops packets, it can take a long time to fail.
5. `sendLine(fd, "LOGIN " + username)` and then `recvLine(fd, reply)`. This first reply is read **here, in the main thread**, because the receiver thread doesn't exist yet. If either fails, print `Server closed the connection.` and return `-1`.
6. `splitFirstWord(reply, type, text)`. If `type != "OK"`, print `Login failed: <text>`, close the socket and `exit(1)`.
7. Print `text` (`Welcome, alice! You are now connected.`) and return `fd`.

The unread-message lines that follow the `OK` stay in the socket buffer, and the receiver thread prints them as soon as it starts.

### `int main()` (client)

**Phase 1: not connected yet.** Loop while `fd == -1`:

- Print the prompt and `getline`. On Ctrl+D (EOF), `return 0`.
- `connect <ip> <user>`: if either part is missing, print `Usage: connect <server IP> <username>`. Otherwise call `fd = connectAndLogin(...)`.
- `shutdown`: `return 0`.
- Anything else non-empty: print `You are not connected. Use: connect <server IP> <username>`.

**Phase 2: connected.**

1. `std::thread receiver(receiverThread, fd); receiver.detach();`
   - `detach()` means "run independently; I will never `join()` you". The thread ends when the process ends.
2. Loop forever:
   - `getline`. On EOF (Ctrl+D), pretend the user typed `shutdown`.
   - `splitFirstWord(line, command, args)`.
   - The branches translate user commands into protocol lines:

| User types | Client checks | Sends |
|---|---|---|
| (empty line) | n/a | nothing, just redraws the prompt |
| `sendmessage <user> <text>` | both parts present, else prints `Usage: sendmessage <user> <message>` | `SEND <user> <text>` |
| `getmessages <user>` | user present, else prints `Usage: getmessages <user>` | `GET <user>` |
| `deletemessages <user>` | user present, else prints `Usage: deletemessages <user>` | `DELETE <user>` |
| `getuserlist` | n/a | `LIST` |
| `shutdown` | n/a | `QUIT`, then exits (see below) |
| `help` | n/a | nothing, prints the help |
| `connect ...` | n/a | nothing, prints `Already connected.` |
| anything else | n/a | nothing, prints `Unknown command '<x>'. Type 'help' for the list.` |

The client does **not** check whether a user exists. The server does that and replies with `ERR`, which the receiver prints as `Error: ...`.

**The `shutdown` branch:**

1. `quitting = true`, so the receiver knows the disconnect is intentional.
2. `sendLine(fd, "QUIT")`.
3. `shutdown(fd, SHUT_RDWR)` and then `close(fd)`.
4. Print `Disconnected. Goodbye!` and `return 0`.

The client doesn't wait for the server's `OK Goodbye!`. Either way, the server sees the connection close and logs the user out.

---

## 9. tests.cpp: unit tests

`make test` builds `tests` from `tests.cpp` plus `commands.cpp` plus `storage.cpp`, so the **real** code is tested, and then runs it.

### Helpers

| Helper | What it does |
|---|---|
| `check(condition, name)` | Prints `PASS name` or `FAIL name` and updates the `passed`/`failed` counters |
| `contains(text, part)` | `text.find(part) != npos` |
| `resetStorage()` | Writes `test_users.txt` (alice, bob, carol, dave, eve), deletes `test_messages.txt`, and calls `initStorage` on them. This gives a clean state, and the real files are never touched |
| `struct FakeClient` | Two connected socket ends: `serverEnd` (passed to `handleLogin`/`handleCommand`) and `clientEnd` (the test reads replies from it) |
| `makeFakeClient()` | `socketpair(AF_UNIX, SOCK_STREAM, 0, fds)` creates two sockets already connected to each other inside one process, so no network is needed. It also sets a 1-second receive timeout (`SO_RCVTIMEO`) so a missing reply fails the test instead of hanging forever |
| `readReply(c)` | One `recvLine` from `clientEnd`. Returns `"<no reply>"` on timeout |

### Test groups (50 checks total)

| Group | Checks | What it proves |
|---|---|---|
| `[1] testStringHelpers` | 5 | `splitFirstWord` with normal input, a single word and extra spaces; `trim` |
| `[2] testMessageFormat` | 4 | Format/parse round trip, including `|` in the text; rejects garbage and a bad flag |
| `[3] testStorage` | 12 | Valid/invalid users; history in both directions; unread delivered exactly once; **persistence** (re-`initStorage` and the data is still there, including the read flag); delete removes only that conversation and is saved to disk |
| `[4] testCommands` | 26 | Login, duplicate login and unknown user; send to offline → unread delivered at login; live delivery plus confirmation; all three invalid-user errors; LIST; GET (header, lines, end marker); DELETE; QUIT returns false; logout; unknown command |
| `[5] testConcurrency` | 3 | 5 threads × 100 `saveMessage` = exactly 500 in memory **and** on disk (proves `storageMutex` works); 5 threads log in as `carol` at once and **exactly 1** succeeds (proves the check-and-insert in `handleLogin` is atomic) |

Lines like `[server] alice connected` in the test output are normal. They come from `logEvent` inside the code being tested.

`testConcurrency` uses **lambdas**, which are small unnamed functions written inline:

```cpp
std::thread([]() { ... })                          // captures nothing
std::thread([&clients, &successes, i]() { ... })   // uses clients/successes by reference, i by value
```

`i` is captured **by value** so that each thread keeps its own number. By reference, all threads would see the loop variable changing underneath them.

---

## 10. Makefile

```make
CXX      = g++
CXXFLAGS = -std=c++17 -Wall -Wextra -pthread
```

| Target | Builds from | Notes |
|---|---|---|
| `all` (default) | `server` and `client` | `make` alone runs this |
| `server` | `server.cpp commands.cpp storage.cpp` | the headers are listed as dependencies, so editing a `.h` rebuilds |
| `client` | `client.cpp` | the client only needs `common.h` |
| `tests` | `tests.cpp commands.cpp storage.cpp` | |
| `test` | runs `./tests` | |
| `clean` | n/a | deletes the binaries and test files |

- `-pthread` is required for `std::thread` / `std::mutex`.
- Recipe lines in a Makefile **must start with a TAB**, not spaces. Breaking this is the most common Makefile mistake when editing on the spot.

---

## 11. End-to-end traces

### A. Server startup

1. `main` installs the signal handlers and calls `initStorage`, which loads `users.txt` and `messages.txt` into memory.
2. It runs `socket`, `setsockopt(SO_REUSEADDR)`, `bind(port 5555)`, `listen`.
3. It logs `Server listening on port 5555...`.
4. It loops on `select` (1-second timeout).

### B. alice connects and logs in

| # | Client (alice) | Server |
|---|---|---|
| 1 | types `connect 127.0.0.1 alice` | n/a |
| 2 | `connectAndLogin`: `socket`, `connect` | `select` wakes, `accept` gives a new fd, which is added to `connections` and gets a new `clientThread` |
| 3 | `sendLine("LOGIN alice")` | `clientThread`: `recvLine` gets `LOGIN alice` and calls `handleLogin` |
| 4 | n/a | `isValidUser` ✓; under `onlineMutex`: not online, so insert `alice → fd` |
| 5 | `recvLine` gets `OK Welcome, alice!...`, prints `Welcome, alice! You are now connected.` | `sendTo(OK ...)`, logs `alice connected` |
| 6 | starts and detaches `receiverThread` | `takeUnreadMessages("alice")` (under `storageMutex`) |
| 7 | receiver prints `No unread messages.` | `sendTo("INFO No unread messages.")` |
| 8 | main waits in `getline` | `clientThread` waits in `recvLine` |

### C. alice sends to bob, who is online

| # | Where | What happens |
|---|---|---|
| 1 | alice main | `sendmessage bob hi` becomes `sendLine("SEND bob hi")` |
| 2 | alice's server thread | `recvLine` → `handleCommand` → SEND branch |
| 3 | | `isValidUser("bob")` ✓ |
| 4 | | lock `onlineMutex`, find bob's fd, **unlock** |
| 5 | | `saveMessage(alice, bob, "hi", false)` locks `storageMutex`, adds the message, rewrites the file, unlocks |
| 6 | | `sendTo(bobFd, "MSG alice hi")`, under `sendMutex` |
| 7 | bob receiver | `recvLine` gets `MSG alice hi` and prints `Message from alice: hi` |
| 8 | alice's server thread | `sendTo(aliceFd, "OK Message delivered to bob.")` |
| 9 | alice receiver | prints `Message delivered to bob.` |

Note that **alice's server thread writes to bob's socket**, and bob's own server thread is not involved at all. This is exactly why `sendMutex` exists: bob's thread might be writing a reply to bob at that same moment.

### D. alice sends to frank, who is offline, and frank logs in later

1. SEND branch: frank is not in `onlineUsers`, so `toFd = -1`.
2. `saveMessage(alice, frank, text, true)` writes `alice|frank|1|text` to the file.
3. alice gets `OK frank is offline. Message will be delivered at their next login.`
4. *(Even if the server restarts now, the message is in `messages.txt` and gets reloaded by `initStorage`.)*
5. frank logs in. `handleLogin` calls `takeUnreadMessages("frank")`, which finds the message, sets `unread=false` and rewrites the file.
6. frank gets `INFO You have 1 unread message(s):` and then `MSG alice text`, displayed as `Message from alice: text`.

### E. The client types `shutdown`

1. Client main: `quitting = true`, sends `QUIT`, `shutdown` + `close` on the socket, prints `Disconnected. Goodbye!`, returns.
2. Server: `handleCommand` gets `QUIT`, sends `OK Goodbye!` and returns `false`. (Or `recvLine` fails first because the client already closed. The result is the same.)
3. `clientThread` breaks out of its loop, calls `logoutUser` (logged as `alice disconnected`), erases the fd from `connections`, and closes it.

### F. The client crashes (`kill -9`, closed terminal, Ctrl+C)

1. The OS closes the client's socket automatically.
2. Server: `recvLine` in alice's thread returns `false`.
3. The same cleanup as in E runs: `logoutUser`, erase, close. `getuserlist` no longer shows alice.

### G. The server is stopped with Ctrl+C

1. The kernel delivers SIGINT, and `onSignal` sets `stopRequested = 1`.
2. `select` returns `-1`/EINTR (or times out within 1 second), so the loop ends.
3. Main: log, lock `connMutex`, then for each fd: `sendTo("SHUTDOWN Server shutting down...")` and `shutdown(fd)`. Unlock.
4. Each client's receiver gets `SHUTDOWN ...`, prints `Server shutting down...` and `Disconnected.`, then `endProcess()` (`_exit`).
5. Each server client thread's `recvLine` returns `false` (because of `shutdown(fd)`), so it runs `logoutUser`, erase, close, and the thread ends.
6. Main: `close(listenFd)`, `join()` all threads, log `All clients disconnected...`, exit 0.

### H. The server crashes (`kill -9`)

1. The OS closes all server sockets.
2. Each client receiver's `recvLine` returns `false`. `quitting` is false, so it prints `Lost connection to the server.` and calls `endProcess()`.
3. No messages are lost, because each one was written to `messages.txt` when it was sent.

---

## 12. System call cheat sheet

| Call | Where | Meaning |
|---|---|---|
| `socket(AF_INET, SOCK_STREAM, 0)` | server, client | Create a TCP (stream) socket for IPv4 and return an fd |
| `setsockopt(SO_REUSEADDR)` | server | Allow re-binding the port right after a restart |
| `bind(fd, addr)` | server | Attach the socket to IP:port |
| `listen(fd, 16)` | server | Start accepting connections; 16 is the queue length for pending connections |
| `accept(fd)` | server | Take one pending connection and return a **new** fd for it |
| `connect(fd, addr)` | client | Connect to the server (the TCP 3-way handshake) |
| `send(fd, buf, n, MSG_NOSIGNAL)` | common.h | Write bytes; may write fewer than `n`; no SIGPIPE |
| `recv(fd, buf, 1, 0)` | common.h | Read bytes; blocks; returns 0 when the other side closed |
| `select(n, &read, 0, 0, &timeout)` | server | Wait until one of several fds is readable, or the timeout passes |
| `shutdown(fd, SHUT_RDWR)` | server, client | End the connection in both directions **without** freeing the fd; wakes up a thread blocked in `recv` |
| `close(fd)` | server, client | Free the fd |
| `socketpair(AF_UNIX, ...)` | tests | Two sockets connected to each other, inside one process |
| `signal(SIGINT, handler)` | server | Run `handler` when Ctrl+C is pressed |
| `signal(SIGPIPE, SIG_IGN)` | server | Ignore SIGPIPE |
| `rename(tmp, real)` | storage | Atomically replace a file |
| `htons` / `htonl` | server, client | Host-to-network byte order (short / long) |
| `inet_pton` | client | Text IP → binary |
| `inet_ntoa` | server | Binary IP → text (not thread-safe; main thread only) |
| `_exit(0)` | client | End the process immediately, with no cleanup |

---

## 13. C++ features cheat sheet

| Feature | Example in our code | Meaning |
|---|---|---|
| `std::string` | everywhere | A text string that grows automatically |
| `std::vector<T>` | `messages`, `threads` | A growable array |
| `std::map<K,V>` | `onlineUsers` | Key → value lookup, kept sorted by key |
| `std::set<T>` | `connections` | A collection of unique values |
| `std::thread t(func, arg)` | server `main` | Start a new thread running `func(arg)` |
| `t.join()` | server shutdown | Wait for the thread to finish |
| `t.detach()` | client `main` | Let it run on its own; never joined |
| `std::mutex` | all the locks | A lock: only one thread can hold it at a time |
| `std::lock_guard<std::mutex> lock(m);` | everywhere | Locks `m` now and **automatically unlocks** when the enclosing `{ }` ends, even on `return` (this pattern is called RAII) |
| `{ ... }` inner block | `logoutUser`, SEND | Used to make a `lock_guard` release early |
| `std::atomic<bool>` | `quitting` | A variable that is safe to share between threads without a mutex |
| `volatile sig_atomic_t` | `stopRequested` | A variable that is safe to set from a signal handler |
| `static` (file level) | storage/commands globals | "Private to this .cpp file" |
| `inline` (in a header) | common.h functions | Allows the definition to sit in a header included by many files |
| `const std::string&` | parameters | Pass by reference without copying, read-only |
| `std::string&` (non-const) | `splitFirstWord` outputs | Pass by reference so the function can write into the caller's variable |
| `for (const auto& x : v)` | loops | Range-based for loop over every element |
| `for (Message& m : messages)` | `takeUnreadMessages` | The same, but by reference so we can **modify** the elements |
| `cond ? a : b` | `formatMessage` | Ternary: `a` if cond is true, else `b` |
| `std::to_string(n)` | replies | Number → string |
| `[&x, i]() { ... }` | tests | A lambda (inline function) capturing `x` by reference and `i` by value |
| `sockaddr_in addr{};` | sockets | `{}` zero-initialises every field |

---

## 14. Practice modifications (tested)

Each code snippet below was applied to a copy of the project, compiled with `make` with no warnings, and run. Practise them before the demo.

**General recipe:** a new command needs a branch in the client `main()` and a branch in `handleCommand()`. Then run `make && make test`.

### 14.1 Add a `whoami` command

**client.cpp**, in `main()`. Add this just **above** `else if (command == "help") {`:

```cpp
        else if (command == "whoami") {
            sendLine(fd, "WHOAMI");
        }
```

**commands.cpp**, in `handleCommand()`. Add this just **above** the comment `// ---------------- anything else ----------------`:

```cpp
    // ---------------- WHOAMI ----------------
    else if (command == "WHOAMI") {
        sendTo(fd, "INFO You are logged in as " + me + ".");
    }

```

Result: `You are logged in as alice.`

### 14.2 Limit message length to 200 characters

**commands.cpp**, SEND branch. Add one `else if` between the usage check and the `isValidUser` check:

```cpp
        if (to.empty() || text.empty()) {
            sendTo(fd, "ERR Usage: sendmessage <user> <message>");
        } else if (text.size() > 200) {                                   // NEW
            sendTo(fd, "ERR Message too long (max 200 characters).");    // NEW
        } else if (!isValidUser(to)) {
```

Result: `Error: Message too long (max 200 characters).`

### 14.3 Add a `broadcast <message>` command (send to everyone online)

**client.cpp**, above `else if (command == "help") {`:

```cpp
        else if (command == "broadcast") {
            if (args.empty()) printLine("Usage: broadcast <message>");
            else sendLine(fd, "BROADCAST " + args);
        }
```

**commands.cpp**, above `// ---------------- anything else ----------------`:

```cpp
    // ---------------- BROADCAST <text> ----------------
    else if (command == "BROADCAST") {
        // Copy everyone else's socket while holding the lock...
        std::vector<int> fds;
        {
            std::lock_guard<std::mutex> lock(onlineMutex);
            for (const auto& entry : onlineUsers) {
                if (entry.first != me) fds.push_back(entry.second);
            }
        }
        // ...then send AFTER unlocking (see LOCK RULE at the top).
        for (int otherFd : fds) {
            sendTo(otherFd, "MSG " + me + " [to everyone] " + args);
        }
        sendTo(fd, "OK Broadcast sent to " + std::to_string(fds.size()) + " user(s).");
        logEvent(me + " broadcast: " + args);
    }

```

Result: the others see `Message from alice: [to everyone] hello all`, and alice sees `Broadcast sent to N user(s).`

Broadcasts are not stored. To store them, call `saveMessage(me, <name>, args, false)` for each user. That would mean copying names as well as fds.

**Why copy, then send?** It keeps `onlineMutex` held only for a moment. Sending while holding it would make every login, LIST and SEND wait for all the network writes.

### 14.4 Limit the number of online users

**commands.cpp**, `handleLogin()`. Add this right **after** the unknown-user check, i.e. after its `return false; }` and before the comment `// 2) Must not already be online.`:

```cpp
    // Limit how many users can be online at once.
    if (getOnlineUsers().size() >= 10) {
        sendTo(fd, "ERR Server is full (max 10 users). Try again later.");
        return false;
    }

```

Result: the client prints `Login failed: Server is full (max 10 users). Try again later.` and exits.

**Follow-up question you might get:** "Is this race-free?" No. Two clients logging in at the same moment when 9 are online could both pass the check. That's because `getOnlineUsers()` locks and unlocks, and the insert happens later under a *separate* lock. The race-free version moves the size check **inside** the existing locked block in step 2, next to `alreadyOnline`, so check and insert are atomic. This is the same reason the duplicate-login check is written that way.

### 14.5 Add timestamps to messages

**commands.cpp:**

1. Add `#include <ctime>` with the other includes.
2. Add this helper below `static std::mutex logMutex;`:

```cpp
// Current time as "HH:MM", e.g. "14:05".
static std::string currentTime() {
    time_t now = time(nullptr);
    struct tm parts;
    localtime_r(&now, &parts);          // _r = thread-safe version of localtime()
    char buf[6];
    strftime(buf, sizeof(buf), "%H:%M", &parts);
    return buf;
}
```

3. In the SEND branch, add this as the first line inside the final `} else {`, just before the `// Look up the receiver's socket` comment:

```cpp
            text = "[" + currentTime() + "] " + text;   // add a timestamp
```

Result: `Message from alice: [14:05] hi`. The time is stored in `messages.txt`, so it also shows in `getmessages` and in unread messages.

**`make test` will then report 4 failures.** The tests that compare exact message text (the offline message at login, real-time delivery, and the two history lines) don't expect the `[HH:MM] ` prefix. This is expected. Update those `check(...)` strings, or compare with `contains(...)` instead.

**Why `localtime_r`?** Plain `localtime()` returns a pointer to one shared static buffer. Two threads calling it at once could overwrite each other's result. `localtime_r` writes into *our* `parts` variable instead.

### 14.6 Small one-line changes

| Request | Where | Change |
|---|---|---|
| Change how incoming messages look, e.g. `[alice]: hi` | client.cpp `receiverThread`, the `MSG` branch | `printLine("[" + sender + "]: " + text);` |
| Change the port | common.h | `const int PORT = 6000;`, then `make` on **every** machine |
| Add a new user | users.txt | add a line, then restart the server |
| Change an error message | commands.cpp | edit the string in the matching `sendTo(fd, "ERR ...")` |
| Change the shutdown message | server.cpp, end of `main` | `"SHUTDOWN Server shutting down..."` |
| Make the server tell everyone when someone logs in | commands.cpp `handleLogin`, after `OK Welcome` | build an fd list exactly like 14.3, then send `MSG server <name> has joined` (or a new `INFO` line) |

---

## 15. Likely examiner questions and answers

**Q: How many threads does the server have?**
One main thread, plus one per connected client. With 5 clients there are 6. Each client thread lives from `accept()` until that client disconnects.

**Q: Why does the client need two threads?**
It must wait for the keyboard (`getline`) and for the network (`recv`) at the same time. Both calls block. With one thread, an incoming message couldn't be shown while we wait for typing.

**Q: What shared data is there, and how is it protected?**
See section 3: the messages (`storageMutex`), the online users (`onlineMutex`), socket writes (`sendMutex`), console output (`logMutex`) and the open-sockets set (`connMutex`). Each is locked with `lock_guard`.

**Q: How do you avoid deadlock?**
The big locks are never nested: we copy data out, unlock, then lock the next one. The send and log locks are leaves; we never take another lock while holding them. We never `join()` a thread while holding a lock it needs. See section 3.

**Q: What would happen without `onlineMutex`?**
Two threads could modify the `std::map` at the same time, for example a login inserting while a logout erases. This corrupts its internal tree and can crash the server. Two simultaneous logins as the same name could also both succeed.

**Q: What would happen without `sendMutex`?**
If two threads write to the same client at once, the bytes of the two lines can interleave, and the client receives a garbled line.

**Q: What would happen without `storageMutex`?**
Two threads doing `push_back` on the same vector at once can corrupt it or lose messages. Two threads writing `messages.txt` at once could also mix their contents. The concurrency test (500 saves from 5 threads) checks this.

**Q: How does the server notice that a client died?**
`recv()` returns 0 (closed) or -1 (error). That makes `recvLine` return `false`, which ends the loop in `clientThread`, and `logoutUser` runs. This works even for `kill -9`, because the OS closes the dead process's sockets.

**Q: How does shutdown work?**
Ctrl+C sends SIGINT. The handler only sets a flag. `select()`'s 1-second timeout (or the EINTR) lets main see the flag. Main sends `SHUTDOWN` to every socket and calls `shutdown()` on it, which unblocks each client thread's `recv`. Then it joins all the threads.

**Q: Why not do the shutdown work inside the signal handler?**
The handler can interrupt code that is holding a mutex. If the handler tried to take that mutex, it would deadlock on itself. Only async-signal-safe actions, like setting a `sig_atomic_t` flag, are allowed there.

**Q: Why `select()`?**
`accept()` alone blocks forever, so we'd never notice the stop flag. `select()` waits on the listening socket *and* the keyboard, with a timeout. That is I/O multiplexing.

**Q: Why ignore SIGPIPE?**
Writing to a socket whose peer has closed raises SIGPIPE, which kills the process by default. One client vanishing would then kill the server. We ignore it, and also pass `MSG_NOSIGNAL` to `send`.

**Q: How do you know where one message ends?**
Every message is one line ending in `'\n'`. TCP is a byte stream, so `recvLine` reads one byte at a time until `'\n'`.

**Q: How are offline messages handled?**
They are stored with `unread=1`. At login, `takeUnreadMessages` returns them and sets `unread=0` under one lock, so each is delivered exactly once.

**Q: What happens if the server crashes while saving?**
We write to `messages.txt.tmp` and then `rename()` it over the real file. `rename` is atomic, so the old file stays complete.

**Q: Why flat files and not SQLite?**
The spec allows either. Text files need no library, can be inspected with `cat`, and are easy to explain. The trade-off is that every change rewrites the whole file.

**Q: How do you prevent the same user logging in twice?**
In `handleLogin`, the "is the name already in `onlineUsers`?" check and the insert happen under the same `onlineMutex` lock, so only one of two simultaneous attempts can win. The test with 5 simultaneous logins proves it.

**Q: Why `shutdown()` and then `close()`, not just `close()`?**
`shutdown()` wakes up a thread that is blocked in `recv()` on that socket. `close()` from another thread doesn't reliably do that, and it frees the fd number while the other thread is still using it.

**Q: What is `socketpair` in the tests?**
Two sockets connected to each other inside one process. We give one end to `handleCommand` as if it were a client, and read the replies from the other end. This tests the real command code without a network.

**Q: Why does the client use `_exit()`?**
See the `endProcess()` section above. Normal `exit()` from the receiver thread waited on the stdin lock held by the main thread's `getline`, and the client froze until Enter was pressed. We found this during testing.

---

## 16. Known limitations

Admit these openly if asked. Each one is a conscious trade-off for simplicity.

1. **One global `sendMutex`.** A client that stops reading can stall sends to everyone once its socket buffer fills up.
2. **Race window in SEND.** If the receiver disconnects between the lookup and the send, the live delivery fails, but the message stays in the history.
3. **Lines over 4096 characters** disconnect the sender.
4. **Save errors are silent**, and there is no `fsync()`.
5. **The whole message file is rewritten on every change**, which is O(n).
6. **`users.txt` is only read at startup.**
7. **No passwords or encryption.** Anyone who knows a valid username can log in, and the traffic is plain text.
8. **The `threads` vector grows** by one entry per connection until shutdown.
9. **`connect` only accepts numeric IPv4 addresses** (or `localhost`).
10. **Incoming messages can visually disturb a half-typed command**, though what was typed is still in the input buffer.
