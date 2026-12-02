// =====================================================================
// commands.cpp  -  COMMAND HANDLING on the server
// =====================================================================
//
// HOW TO ADD A NEW COMMAND (e.g. "whoami"):
//   1. client.cpp : add an `else if (command == "whoami")` branch in the
//                   main loop that sends a protocol line, e.g. "WHOAMI".
//   2. here       : add an `else if (command == "WHOAMI")` branch in
//                   handleCommand() that does the work and replies with
//                   sendTo(conn, "OK ...") / "INFO ..." / "ERR ...".
//   That's it - the client prints OK/INFO/ERR replies automatically.
//
// ---------------------------------------------------------------------
// SHARED DATA AND THE MUTEXES THAT PROTECT IT
// ---------------------------------------------------------------------
//   onlineUsers     map username -> Connection    protected by onlineMutex
//   each socket     writing to that one client    protected by its own
//                                                 Connection::writeMutex
//   std::cout       server console output         protected by logMutex
//   messages        see storage.cpp               protected by storageMutex
//
// LOCK ORDER (this is how we avoid DEADLOCK):
//   When a thread needs more than one lock, it takes them in this order:
//
//       1. one Connection's writeMutex   (only handleLogin holds it while
//                                         taking other locks)
//       2. onlineMutex
//       3. storageMutex                  (taken inside storage.cpp)
//       4. logMutex                      (never held while taking another)
//
//   A thread may skip a level but NEVER goes back up the list: e.g. it
//   never calls sendTo() (level 1) while holding onlineMutex (level 2).
//   It also never holds two Connections' writeMutexes at the same time.
//   A deadlock needs a CYCLE of threads, each waiting for a lock that the
//   next one holds. With this rule every waiting thread waits for a lock
//   with a BIGGER number than the one it holds, so going round a cycle
//   the numbers would keep growing and yet come back to where they
//   started - impossible. No cycle, so no deadlock.
// =====================================================================

#include "commands.h"
#include "common.h"     // sendLine(), splitFirstWord()
#include "storage.h"    // isValidUser(), saveMessage(), ...

#include <sys/socket.h> // setsockopt(), shutdown()
#include <sys/time.h>   // timeval
#include <unistd.h>     // close()

#include <iostream>
#include <map>

static std::map<std::string, ConnPtr> onlineUsers;   // who is online, and their connection
static std::mutex onlineMutex;
static std::mutex logMutex;

// ---------------------------------------------------------------------
// Connection: set the send timeout when created, close the socket when
// the last ConnPtr to it is destroyed.
// ---------------------------------------------------------------------
Connection::Connection(int socketFd, int sendTimeoutMs) : fd(socketFd) {
    timeval timeout;
    timeout.tv_sec = sendTimeoutMs / 1000;
    timeout.tv_usec = (sendTimeoutMs % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

Connection::~Connection() {
    close(fd);
}

// ---------------------------------------------------------------------
void logEvent(const std::string& text) {
    std::lock_guard<std::mutex> lock(logMutex);
    std::cout << "[server] " << text << std::endl;
}

// ---------------------------------------------------------------------
// sendWhileLocked: send one line. CALLER MUST HOLD conn.writeMutex.
//
// If the send fails (client gone) or times out (client stopped reading),
// part of the line may already have been sent, so this connection's
// stream of lines is broken. We shutdown() the socket: that wakes up the
// client's own thread (blocked in recv()), which then logs the user out
// and cleans up. Every later send to this socket fails immediately.
// ---------------------------------------------------------------------
static bool sendWhileLocked(Connection& conn, const std::string& line) {
    if (sendLine(conn.fd, line)) return true;
    shutdown(conn.fd, SHUT_RDWR);
    return false;
}

// ---------------------------------------------------------------------
// sendTo: all other server writes go through here.
// Without the lock, if two threads write to bob's socket at the same
// moment, their bytes could interleave and bob would get a garbled line.
// The lock belongs to bob's Connection, so writes to OTHER clients never
// wait for bob.
// ---------------------------------------------------------------------
bool sendTo(const ConnPtr& conn, const std::string& line) {
    std::lock_guard<std::mutex> lock(conn->writeMutex);
    return sendWhileLocked(*conn, line);
}

// ---------------------------------------------------------------------
std::vector<std::string> getOnlineUsers() {
    std::lock_guard<std::mutex> lock(onlineMutex);
    std::vector<std::string> names;
    for (const auto& entry : onlineUsers) {   // std::map is already sorted by key
        names.push_back(entry.first);
    }
    return names;
}

// ---------------------------------------------------------------------
void logoutUser(const std::string& username) {
    {
        std::lock_guard<std::mutex> lock(onlineMutex);
        onlineUsers.erase(username);
    }   // <- onlineMutex is released here, before we log
    logEvent(username + " disconnected");
}

// ---------------------------------------------------------------------
// handleLogin: "LOGIN <username>"
// ---------------------------------------------------------------------
bool handleLogin(const ConnPtr& conn, const std::string& username) {
    // 1) Must be a single word that appears in users.txt.
    if (username.empty() || username.find(' ') != std::string::npos) {
        sendTo(conn, "ERR Invalid username.");
        return false;
    }
    if (!isValidUser(username)) {
        sendTo(conn, "ERR Unknown user '" + username + "'. Access denied.");
        logEvent("Rejected login for unknown user '" + username + "'");
        return false;
    }

    // 2) Hold this connection's write lock for the rest of the login.
    //    As soon as we are in onlineUsers, other threads can find us and
    //    send us chat messages. Holding the lock makes them wait until the
    //    welcome line and the unread messages have been sent. Otherwise a
    //    "MSG ..." could arrive BEFORE "OK Welcome", and the client (which
    //    expects OK as the first reply) would think the login failed.
    std::lock_guard<std::mutex> writeLock(conn->writeMutex);

    // 3) Check + insert + collect unread messages as ONE step under
    //    onlineMutex (lock order: onlineMutex, then storageMutex inside
    //    takeUnreadMessages).
    //    - If two clients log in as "alice" at the same moment, only ONE
    //      can find the name missing and insert it.
    //    - A SEND to us also saves its message under onlineMutex, so it
    //      happens either completely before this block (we collect the
    //      message here as unread) or completely after it (the sender sees
    //      us online and delivers it live). It can't fall in between.
    bool alreadyOnline;
    std::vector<Message> unread;
    {
        std::lock_guard<std::mutex> lock(onlineMutex);
        alreadyOnline = (onlineUsers.count(username) > 0);
        if (!alreadyOnline) {
            onlineUsers[username] = conn;
            unread = takeUnreadMessages(username);
        }
    }

    // We already hold writeMutex, so we use sendWhileLocked() here.
    // (Calling sendTo() would try to lock the same mutex again and the
    //  thread would wait for itself forever.)
    if (alreadyOnline) {
        sendWhileLocked(*conn, "ERR User '" + username + "' is already logged in from another client.");
        logEvent("Rejected duplicate login for '" + username + "'");
        return false;
    }

    sendWhileLocked(*conn, "OK Welcome, " + username + "! You are now connected.");
    logEvent(username + " connected");

    // 4) Deliver messages that arrived while this user was offline.
    if (unread.empty()) {
        sendWhileLocked(*conn, "INFO No unread messages.");
    } else {
        sendWhileLocked(*conn, "INFO You have " + std::to_string(unread.size()) + " unread message(s):");
        for (const Message& m : unread) {
            sendWhileLocked(*conn, "MSG " + m.from + " " + m.text);
        }
    }
    return true;
}   // <- writeLock released here: queued chat messages can now be sent

// ---------------------------------------------------------------------
// handleCommand: one big if / else-if chain - one branch per command.
// `me` is the logged-in user who sent the command.
// ---------------------------------------------------------------------
bool handleCommand(const ConnPtr& conn, const std::string& me, const std::string& line) {
    std::string command, args;
    splitFirstWord(line, command, args);

    // ---------------- SEND <user> <text> ----------------
    if (command == "SEND") {
        std::string to, text;
        splitFirstWord(args, to, text);

        if (to.empty() || text.empty()) {
            sendTo(conn, "ERR Usage: sendmessage <user> <message>");
        } else if (!isValidUser(to)) {
            sendTo(conn, "ERR User '" + to + "' does not exist.");
        } else {
            // Look up the receiver AND save the message as ONE step under
            // onlineMutex, so a login of `to` can't happen in between
            // (see step 3 of handleLogin).
            ConnPtr toConn;    // stays empty (nullptr) if `to` is offline
            {
                std::lock_guard<std::mutex> lock(onlineMutex);
                auto it = onlineUsers.find(to);
                if (it != onlineUsers.end()) toConn = it->second;
                bool offline = (toConn == nullptr);
                saveMessage(me, to, text, offline);   // offline -> stored as unread
            }
            // onlineMutex is released BEFORE sending (lock order). Our
            // toConn copy keeps the receiver's Connection alive, so even if
            // they disconnect right now, their socket stays open until we
            // are done and its fd can't be handed to a different client.

            if (toConn == nullptr) {
                sendTo(conn, "OK " + to + " is offline. Message will be delivered at their next login.");
            } else if (sendTo(toConn, "MSG " + me + " " + text)) {
                sendTo(conn, "OK Message delivered to " + to + ".");
            } else {
                sendTo(conn, "ERR Could not deliver to " + to + " (connection lost). It is saved in the history.");
            }
            logEvent(me + " -> " + to + ": " + text);
        }
    }

    // ---------------- GET <user> ----------------
    else if (command == "GET") {
        if (args.empty()) {
            sendTo(conn, "ERR Usage: getmessages <user>");
        } else if (!isValidUser(args)) {
            sendTo(conn, "ERR User '" + args + "' does not exist.");
        } else {
            std::vector<Message> history = getConversation(me, args);
            if (history.empty()) {
                sendTo(conn, "INFO No messages with " + args + ".");
            } else {
                sendTo(conn, "INFO --- " + std::to_string(history.size()) +
                             " message(s) between " + me + " and " + args + " ---");
                for (const Message& m : history) {
                    sendTo(conn, "INFO " + m.from + " -> " + m.to + ": " + m.text);
                }
                sendTo(conn, "INFO --- end ---");
            }
        }
    }

    // ---------------- DELETE <user> ----------------
    else if (command == "DELETE") {
        if (args.empty()) {
            sendTo(conn, "ERR Usage: deletemessages <user>");
        } else if (!isValidUser(args)) {
            sendTo(conn, "ERR User '" + args + "' does not exist.");
        } else {
            int count = deleteConversation(me, args);
            sendTo(conn, "OK Deleted " + std::to_string(count) + " message(s) with " + args + ".");
            logEvent(me + " deleted " + std::to_string(count) + " message(s) with " + args);
        }
    }

    // ---------------- LIST ----------------
    else if (command == "LIST") {
        std::vector<std::string> names = getOnlineUsers();
        std::string list;
        for (size_t i = 0; i < names.size(); i++) {
            if (i > 0) list += ", ";
            list += names[i];
        }
        sendTo(conn, "INFO Online users (" + std::to_string(names.size()) + "): " + list);
    }

    // ---------------- QUIT ----------------
    else if (command == "QUIT") {
        sendTo(conn, "OK Goodbye!");
        return false;                       // tells server.cpp to disconnect
    }

    // ---------------- anything else ----------------
    else {
        sendTo(conn, "ERR Unknown command '" + command + "'.");
    }

    return true;                            // keep the connection open
}
