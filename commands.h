// =====================================================================
// commands.h  -  COMMAND HANDLING on the server
// =====================================================================
//
// server.cpp reads a line from a client and hands it to the functions
// here. This file decides WHAT to do for each command (LOGIN, SEND, GET,
// DELETE, LIST, QUIT) and keeps the list of ONLINE users.
// =====================================================================

#ifndef COMMANDS_H
#define COMMANDS_H

#include <string>
#include <vector>

// Print an event on the server console, e.g. "[server] alice connected".
// Thread-safe (uses a mutex so lines from different threads don't mix).
void logEvent(const std::string& text);

// Send one line to a client. Thread-safe: several threads may want to
// write to the same client at once (e.g. alice and carol both message bob).
bool sendTo(int fd, const std::string& line);

// Handle "LOGIN <username>". Checks the user exists and is not already
// online, then sends the welcome + any unread messages.
// Returns true if the login succeeded.
bool handleLogin(int fd, const std::string& username);

// Handle one command from a logged-in user `me`.
// Returns false when the client should be disconnected (QUIT), else true.
bool handleCommand(int fd, const std::string& me, const std::string& line);

// Remove `username` from the online list (called when the client leaves).
void logoutUser(const std::string& username);

// Names of everyone currently online (sorted alphabetically).
std::vector<std::string> getOnlineUsers();

#endif // COMMANDS_H
