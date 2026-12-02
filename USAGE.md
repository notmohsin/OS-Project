# Usage Guide

This guide covers how to build the project, run the server and clients, use every command, run across several machines, and fix common problems.

- [1. Requirements](#1-requirements)
- [2. Building](#2-building)
- [3. Running the server](#3-running-the-server)
- [4. Running a client](#4-running-a-client)
- [5. Client commands with example output](#5-client-commands-with-example-output)
- [6. Running on several machines](#6-running-on-several-machines)
- [7. Managing users and message data](#7-managing-users-and-message-data)
- [8. Running the tests](#8-running-the-tests)
- [9. Demo script](#9-demo-script)
- [10. Troubleshooting](#10-troubleshooting)
- [11. Debugging tip: talk to the server by hand](#11-debugging-tip-talk-to-the-server-by-hand)

---

## 1. Requirements

- Linux (any distribution). The code uses Linux system calls such as `socket`, `select` and `send` with `MSG_NOSIGNAL`.
- `g++` with C++17 support (GCC 7 or newer) and `make`.
  - Ubuntu/Debian: `sudo apt install build-essential`
  - Fedora: `sudo dnf install gcc-c++ make`
  - Arch: `sudo pacman -S base-devel`

No other libraries are needed.

## 2. Building

From the project folder:

```bash
make            # builds ./server and ./client
make test       # builds ./tests and runs them
make clean      # deletes the compiled programs and test files
```

`make` only rebuilds what changed. After editing any `.cpp` or `.h` file, run `make` again.

## 3. Running the server

### Starting it

**Run the server from the project folder**, because it reads `users.txt` and `messages.txt` from the current directory:

```bash
cd OS-Project
./server
```

Output:

```
[server] Server listening on port 5555. Press Ctrl+C or type 'quit' to stop.
```

Keep it in the **foreground**, in its own terminal window. Don't start it with `./server &`: the server reads the keyboard, and a background program that reads the keyboard gets paused by the shell.

### What the server window shows

The server prints a line for every event. These are all the lines it can print:

| Server console line | Meaning |
|---|---|
| `New connection from 127.0.0.1` | A client opened a TCP connection (not logged in yet) |
| `alice connected` | alice logged in successfully |
| `Rejected login for unknown user 'mallory'` | The name is not in `users.txt` |
| `Rejected duplicate login for 'alice'` | alice is already logged in somewhere else |
| `alice -> bob: hello` | A message was sent (delivered live, or stored as unread) |
| `alice deleted 2 message(s) with bob` | alice used `deletemessages bob` |
| `alice disconnected` | alice quit, crashed or lost the connection |
| `Shutting down. Notifying all clients...` | The server is stopping |
| `All clients disconnected. Messages are saved in messages.txt. Bye!` | Shutdown finished |

### Commands you can type in the server window

| Type | Effect |
|---|---|
| `users` | Prints who is online, e.g. `[server] Online: alice bob carol` |
| `quit` | Graceful shutdown (same as Ctrl+C) |

### Stopping the server

There are three ways to stop it. Each one sends `Server shutting down...` to every client, waits for all client threads to finish, and exits:

1. Press **Ctrl+C** in the server window. This sends the `SIGINT` signal.
2. Type **`quit`** and press Enter.
3. From another terminal, run `kill <pid>`, which sends `SIGTERM`. Find the pid with `pgrep server`.

Messages are saved to disk every time something changes, so nothing is lost when the server stops. Even `kill -9` loses no saved messages; clients just won't receive the shutdown notice.

Example shutdown output (the `^C` is printed by the terminal):

```
^C[server] Shutting down. Notifying all clients...
[server] alice disconnected
[server] bob disconnected
[server] eve disconnected
[server] All clients disconnected. Messages are saved in messages.txt. Bye!
```

## 4. Running a client

Open a new terminal for each user:

```bash
./client
```

```
Messaging client. Type: connect <server IP> <username>
> connect 127.0.0.1 alice
Welcome, alice! You are now connected.
No unread messages.
>
```

- `<server IP>` must be a numeric IPv4 address such as `127.0.0.1` or `192.168.1.20`, or the word `localhost`. Other hostnames are not supported.
- `<username>` must be listed in the server's `users.txt`.
- Before connecting, only `connect` and `shutdown` work. Anything else prints `You are not connected. Use: connect <server IP> <username>`.
- If the server is unreachable, you can try `connect` again.
- If the server **rejects** the username, the client prints the reason and exits:

```
> connect 127.0.0.1 mallory
Login failed: Unknown user 'mallory'. Access denied.
```
```
> connect 127.0.0.1 alice          (while alice is already logged in elsewhere)
Login failed: User 'alice' is already logged in from another client.
```

The client stores nothing on disk. All history lives on the server.

## 5. Client commands with example output

All of the example output below comes from a real test run.

### `sendmessage <user> <message>`

This sends a message. The message can contain spaces and any characters, including `|`.

```
> sendmessage bob hello bob | from alice
Message delivered to bob.
```

On bob's screen, immediately:

```
Message from alice: hello bob | from alice
```

If the receiver is **offline**, the message is stored and shown when they next log in:

```
> sendmessage frank you are offline
frank is offline. Message will be delivered at their next login.
```

Later, when frank logs in:

```
Welcome, frank! You are now connected.
You have 1 unread message(s):
Message from bob: you are offline
```

If the receiver does not exist:

```
> sendmessage mallory hi
Error: User 'mallory' does not exist.
```

If an argument is missing, the client prints `Usage: sendmessage <user> <message>`.

### `getmessages <user>`

This shows every message exchanged with `<user>`, in both directions, oldest first:

```
> getmessages bob
--- 1 message(s) between alice and bob ---
alice -> bob: hello bob | from alice
--- end ---
```

Other possible replies are `No messages with bob.` and `Error: User 'mallory' does not exist.`

### `deletemessages <user>`

This deletes every message to or from `<user>`. History is shared, so the messages disappear for both users.

```
> deletemessages bob
Deleted 1 message(s) with bob.
> getmessages bob
No messages with bob.
```

### `getuserlist`

This lists the users who are currently online:

```
> getuserlist
Online users (5): alice, bob, carol, dave, eve
```

### `shutdown`

This disconnects and exits. The server removes you from the online list:

```
> shutdown
Disconnected. Goodbye!
```

Pressing **Ctrl+D** does the same. Pressing **Ctrl+C**, or closing the terminal, kills the client immediately. The server notices the closed connection and also removes the user.

### `help`

This prints the command list.

### When the server stops or crashes

| Event | What every client prints, before it exits |
|---|---|
| The server shuts down gracefully (Ctrl+C / `quit`) | `Server shutting down...` then `Disconnected.` |
| The server crashes or the network drops | `Lost connection to the server.` |

## 6. Running on several machines

In the demo, one student runs the server and the others connect from their laptops.

**1. Use the same network.** All machines must be on the same Wi-Fi or LAN.

**2. Find the server's IP address** on the server machine:

```bash
hostname -I            # e.g. 192.168.1.20
```

**3. Open port 5555 in the server machine's firewall:**

```bash
sudo ufw allow 5555/tcp                                    # Ubuntu (ufw)
sudo firewall-cmd --add-port=5555/tcp                      # Fedora (firewalld, until reboot)
```

**4. Check that the port is reachable** from a client machine:

```bash
nc -zv 192.168.1.20 5555     # "succeeded" / "open" = OK
```

**5. Connect:** in the client, type `connect 192.168.1.20 alice`.

Things that commonly go wrong:

- **Campus or guest Wi-Fi often blocks devices from talking to each other** ("client isolation"). If nothing can connect even with the firewall open, use a phone hotspot or a wired switch instead.
- **Virtual machines** must use **bridged** networking, not NAT. Otherwise other laptops can't reach the server.
- **Two groups running a server on the same machine** will clash on port 5555. Change `const int PORT = 5555;` in `common.h`, then run `make` on **every** machine, because client and server must use the same port.
- **Rehearse this exact setup before presentation day.** The demo is run from the Moodle download, so test that copy.

## 7. Managing users and message data

### Adding or removing a user

Edit `users.txt` (one name per line, and lines starting with `#` are ignored), then **restart the server**. The file is only read at startup.

```
# Valid users - one name per line. Lines starting with '#' are ignored.
alice
bob
carol
dave
eve
frank
```

Usernames must be a single word, with no spaces and no `|` characters.

### Viewing the stored messages

`messages.txt` is plain text, one message per line, in the form `from|to|unread|text`:

```bash
cat messages.txt
```
```
bob|frank|0|you are offline
carol|eve|0|burst
```

`unread` is `1` while the receiver hasn't seen the message yet (they were offline), and `0` after it has been delivered.

### Clearing all history

**Stop the server first**, then delete the file:

```bash
rm messages.txt
```

If you delete it while the server is running, the server still has the whole history in memory, and it writes all of it back the next time it rewrites the file (after a `deletemessages`, or a login that delivers unread messages).

## 8. Running the tests

```bash
make test
```

The test program prints `PASS` or `FAIL` for each check. Lines starting with `[server]` are normal log output from the command handlers being tested. The last line should be:

```
55 passed, 0 failed
```

The tests use their own temporary files (`test_users.txt`, `test_messages.txt`) and delete them afterwards, so they never touch the real `users.txt` or `messages.txt`. You can run them while the server is running.

What the tests cover is listed in [README.md](README.md#testing).

## 9. Demo script

This script needs one server terminal and at least 5 client terminals. It covers every item in the grading guidelines.

| # | Where | Type | You should see |
|---|---|---|---|
| 0 | anywhere | `make clean && make && make test` | `55 passed, 0 failed` |
| 1 | server | `rm -f messages.txt` (optional fresh start), then `./server` | `Server listening on port 5555...` |
| 2 | clients 1–5 | `./client`, then `connect <IP> alice` (then bob, carol, dave, eve) | `Welcome, alice! ...` and `[server] alice connected` |
| 3 | alice | `getuserlist` | `Online users (5): alice, bob, carol, dave, eve` |
| 4 | alice | `sendmessage bob hi bob` | bob sees `Message from alice: hi bob` immediately |
| 5 | bob, carol, dave, eve | `sendmessage alice hello` at the same time | alice gets all four messages (concurrency) |
| 6 | alice | `sendmessage mallory hi` | `Error: User 'mallory' does not exist.` |
| 7 | client 6 | `./client`, then `connect <IP> alice` | `Login failed: User 'alice' is already logged in...` |
| 8 | bob | `sendmessage frank see you later` | `frank is offline. Message will be delivered...` |
| 9 | alice | `getmessages bob` | the history between alice and bob |
| 10 | alice | `deletemessages bob`, then `getmessages bob` | `Deleted N message(s)...`, then `No messages with bob.` |
| 11 | carol | `shutdown` | carol exits; alice's `getuserlist` no longer shows carol |
| 12 | dave | close the terminal window, or press Ctrl+C | `[server] dave disconnected`; dave leaves the list |
| 13 | server | **Ctrl+C** | every client prints `Server shutting down...` and exits |
| 14 | server | `./server` again | starts again, with history loaded from `messages.txt` |
| 15 | client 6 | `connect <IP> frank` | `You have 1 unread message(s):` and `Message from bob: see you later` (**proves persistence**) |
| 16 | anywhere | `make test` | run the test cases, as the guidelines ask |

## 10. Troubleshooting

| Problem | Cause | Fix |
|---|---|---|
| `Error: could not read users.txt (run the server from the project folder)` | The server was started from another directory, or `users.txt` is missing or empty | `cd` into the project folder; make sure `users.txt` has at least one name |
| `bind: Address already in use` | Another server, possibly another group's, is already using port 5555 | Stop it (`pkill -x server`), or change `PORT` in `common.h` and rebuild everything |
| `Could not connect to X:5555 (is the server running? firewall?)` | The server isn't running, the IP is wrong, or the firewall rejects the connection | Check `hostname -I` on the server; open the port (section 6) |
| `connect` hangs for a long time, then fails | The firewall silently drops packets, or Wi-Fi blocks devices from talking to each other | Open the port; try a phone hotspot |
| `Invalid IP address: myserver` | A hostname was used | Use the numeric IP or `localhost` |
| `Login failed: Unknown user ...` | The name isn't in `users.txt` | Add it and restart the server |
| `Login failed: User 'x' is already logged in...` | The same name is already connected | Use another name, or `shutdown` the other client |
| `Lost connection to the server.` while chatting | The server crashed or the network dropped. A single message over 4096 characters also causes this. So does a client that stops reading (e.g. paused with Ctrl+Z) while the server has a lot of data for it: after 2 seconds of being unable to send, the server drops that client | Restart the server and reconnect; keep messages shorter; don't leave a client paused |
| The server window seems frozen after `./server &` | A background process that reads the keyboard gets paused | Run `./server` in the foreground |
| `make: g++: No such file or directory` | No compiler installed | Install it (section 1) |
| `./server: Permission denied` | The file isn't executable, e.g. after unzipping on another system | Run `make clean && make` |
| `getmessages` shows nothing even though messages were sent | Someone ran `deletemessages`, or `messages.txt` was deleted | Expected behaviour |

## 11. Debugging tip: talk to the server by hand

The protocol is plain text, so you can act as a client yourself with `nc` (netcat) and type protocol lines directly. This is handy for showing the examiner exactly what goes over the wire:

```bash
nc 127.0.0.1 5555
LOGIN alice
OK Welcome, alice! You are now connected.
INFO No unread messages.
LIST
INFO Online users (1): alice
SEND bob hi
OK bob is offline. Message will be delivered at their next login.
QUIT
OK Goodbye!
```

The protocol is described in [README.md](README.md#protocol-client--server).
