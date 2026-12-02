// =====================================================================
// commands.cpp  -  COMMAND HANDLING on the server
// =====================================================================
//
// HOW TO ADD A NEW COMMAND (e.g. "whoami"):
//   1. client.cpp : add an `else if (command == "whoami")` branch in the
//                   main loop that sends a protocol line, e.g. "WHOAMI".
//   2. here       : add an `else if (command == "WHOAMI")` branch in
//                   handleCommand() that does the work and replies with
//                   sendTo(fd, "OK ...") / "INFO ..." / "ERR ...".
//   That's it - the client prints OK/INFO/ERR replies automatically.
//
// ---------------------------------------------------------------------
// SHARED DATA AND THE MUTEXES THAT PROTECT IT
// ---------------------------------------------------------------------
//   onlineUsers   map username -> socket fd     protected by onlineMutex
//   (sockets)     writing to any client socket  protected by sendMutex
//   std::cout     server console output         protected by logMutex
//   messages      see storage.cpp               protected by storageMutex
//
// LOCK RULE (this is how we avoid DEADLOCK):
//   - A thread never holds onlineMutex and storageMutex at the same time.
//     We copy what we need out of onlineUsers, unlock, THEN touch storage.
//   - sendMutex and logMutex are "leaf" locks: you may take them while
//     holding another lock, but while holding them we never take any
//     other lock. So no cycle of waiting threads can ever form.
// =====================================================================

#include "commands.h"
#include "common.h"     // sendLine(), splitFirstWord()
#include "storage.h"    // isValidUser(), saveMessage(), ...

#include <iostream>
#include <map>
#include <mutex>

static std::map<std::string, int> onlineUsers;   // who is online, and their socket
static std::mutex onlineMutex;
static std::mutex sendMutex;
static std::mutex logMutex;

// ---------------------------------------------------------------------
void logEvent(const std::string& text) {
    std::lock_guard<std::mutex> lock(logMutex);
    std::cout << "[server] " << text << std::endl;
}

// ---------------------------------------------------------------------
// sendTo: all server writes go through here.
// Without the mutex, if two threads write to bob's socket at the same
// moment, their bytes could interleave and bob would get a garbled line.
// (One global send lock is simpler than one lock per client, and our
//  messages are tiny, so it costs almost nothing.)
// ---------------------------------------------------------------------
bool sendTo(int fd, const std::string& line) {
    std::lock_guard<std::mutex> lock(sendMutex);
    return sendLine(fd, line);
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
bool handleLogin(int fd, const std::string& username) {
    // 1) Must be a single word that appears in users.txt.
    if (username.empty() || username.find(' ') != std::string::npos) {
        sendTo(fd, "ERR Invalid username.");
        return false;
    }
    if (!isValidUser(username)) {
        sendTo(fd, "ERR Unknown user '" + username + "'. Access denied.");
        logEvent("Rejected login for unknown user '" + username + "'");
        return false;
    }

    // 2) Must not already be online. Checking AND inserting happen under
    //    the same lock, so if two clients log in as "alice" at the exact
    //    same moment, only ONE of them can win.
    bool alreadyOnline;
    {
        std::lock_guard<std::mutex> lock(onlineMutex);
        alreadyOnline = (onlineUsers.count(username) > 0);
        if (!alreadyOnline) onlineUsers[username] = fd;
    }
    if (alreadyOnline) {
        sendTo(fd, "ERR User '" + username + "' is already logged in from another client.");
        logEvent("Rejected duplicate login for '" + username + "'");
        return false;
    }

    sendTo(fd, "OK Welcome, " + username + "! You are now connected.");
    logEvent(username + " connected");

    // 3) Deliver messages that arrived while this user was offline.
    std::vector<Message> unread = takeUnreadMessages(username);
    if (unread.empty()) {
        sendTo(fd, "INFO No unread messages.");
    } else {
        sendTo(fd, "INFO You have " + std::to_string(unread.size()) + " unread message(s):");
        for (const Message& m : unread) {
            sendTo(fd, "MSG " + m.from + " " + m.text);
        }
    }
    return true;
}

// ---------------------------------------------------------------------
// handleCommand: one big if / else-if chain - one branch per command.
// `me` is the logged-in user who sent the command.
// ---------------------------------------------------------------------
bool handleCommand(int fd, const std::string& me, const std::string& line) {
    std::string command, args;
    splitFirstWord(line, command, args);

    // ---------------- SEND <user> <text> ----------------
    if (command == "SEND") {
        std::string to, text;
        splitFirstWord(args, to, text);

        if (to.empty() || text.empty()) {
            sendTo(fd, "ERR Usage: sendmessage <user> <message>");
        } else if (!isValidUser(to)) {
            sendTo(fd, "ERR User '" + to + "' does not exist.");
        } else {
            // Look up the receiver's socket, then RELEASE the lock before
            // touching storage (see LOCK RULE at the top of the file).
            int toFd = -1;
            {
                std::lock_guard<std::mutex> lock(onlineMutex);
                auto it = onlineUsers.find(to);
                if (it != onlineUsers.end()) toFd = it->second;
            }

            if (toFd != -1) {
                // Receiver is online: store as already read, deliver now.
                saveMessage(me, to, text, false);
                sendTo(toFd, "MSG " + me + " " + text);
                sendTo(fd, "OK Message delivered to " + to + ".");
            } else {
                // Receiver is offline: store as unread, delivered at next login.
                saveMessage(me, to, text, true);
                sendTo(fd, "OK " + to + " is offline. Message will be delivered at their next login.");
            }
            logEvent(me + " -> " + to + ": " + text);
        }
    }

    // ---------------- GET <user> ----------------
    else if (command == "GET") {
        if (args.empty()) {
            sendTo(fd, "ERR Usage: getmessages <user>");
        } else if (!isValidUser(args)) {
            sendTo(fd, "ERR User '" + args + "' does not exist.");
        } else {
            std::vector<Message> history = getConversation(me, args);
            if (history.empty()) {
                sendTo(fd, "INFO No messages with " + args + ".");
            } else {
                sendTo(fd, "INFO --- " + std::to_string(history.size()) +
                           " message(s) between " + me + " and " + args + " ---");
                for (const Message& m : history) {
                    sendTo(fd, "INFO " + m.from + " -> " + m.to + ": " + m.text);
                }
                sendTo(fd, "INFO --- end ---");
            }
        }
    }

    // ---------------- DELETE <user> ----------------
    else if (command == "DELETE") {
        if (args.empty()) {
            sendTo(fd, "ERR Usage: deletemessages <user>");
        } else if (!isValidUser(args)) {
            sendTo(fd, "ERR User '" + args + "' does not exist.");
        } else {
            int count = deleteConversation(me, args);
            sendTo(fd, "OK Deleted " + std::to_string(count) + " message(s) with " + args + ".");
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
        sendTo(fd, "INFO Online users (" + std::to_string(names.size()) + "): " + list);
    }

    // ---------------- QUIT ----------------
    else if (command == "QUIT") {
        sendTo(fd, "OK Goodbye!");
        return false;                       // tells server.cpp to disconnect
    }

    // ---------------- anything else ----------------
    else {
        sendTo(fd, "ERR Unknown command '" + command + "'.");
    }

    return true;                            // keep the connection open
}
