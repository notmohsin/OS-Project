// =====================================================================
// commands.h  -  COMMAND HANDLING on the server
// =====================================================================
//
// server.cpp reads a line from a client and hands it to the functions
// here. This file decides WHAT to do for each command (LOGIN, SEND, GET,
// DELETE, LIST, QUIT) and keeps the list of ONLINE users.
//
// It also defines `Connection`: the server's object for one connected
// client socket.
// =====================================================================

#ifndef COMMANDS_H
#define COMMANDS_H

#include <memory>      // std::shared_ptr
#include <mutex>
#include <string>
#include <vector>

// If a client stops reading (e.g. its terminal is paused with Ctrl+Z),
// its socket buffer fills up and send() would block FOREVER. With this
// timeout, a send that cannot make progress for 2 seconds fails instead,
// and that client is disconnected.
const int SEND_TIMEOUT_MS = 2000;

// ---------------------------------------------------------------------
// Connection: one connected client socket.
//
// Several threads may use the same Connection at once: the client's own
// thread (replies), any thread sending it a chat message, and the main
// thread at shutdown. So it is always handled through a ConnPtr
// (std::shared_ptr), which counts how many places still use it.
//
//   - writeMutex: only ONE thread may write to this socket at a time,
//     otherwise two lines could interleave into garbage. One lock PER
//     client, so a slow client only delays writes to itself.
//   - The socket is closed in the destructor, which runs when the LAST
//     ConnPtr to it disappears. So the fd number can never be reused by a
//     new client while some thread is still about to send to the old one.
// ---------------------------------------------------------------------
struct Connection {
    int fd;                    // the socket file descriptor
    std::mutex writeMutex;     // held while writing a line to this socket

    // Sets SO_SNDTIMEO on the socket (tests pass a shorter timeout).
    explicit Connection(int socketFd, int sendTimeoutMs = SEND_TIMEOUT_MS);
    ~Connection();             // close(fd)

    // A Connection owns its fd, so copying it would mean two objects that
    // both close() the same socket. Forbid copies.
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
};

using ConnPtr = std::shared_ptr<Connection>;

// Print an event on the server console, e.g. "[server] alice connected".
// Thread-safe (uses a mutex so lines from different threads don't mix).
void logEvent(const std::string& text);

// Send one line to a client. Thread-safe: locks that client's writeMutex.
// Returns false if the send failed or timed out; that client is then
// disconnected (its socket is shut down).
bool sendTo(const ConnPtr& conn, const std::string& line);

// Handle "LOGIN <username>". Checks the user exists and is not already
// online, then sends the welcome + any unread messages.
// Returns true if the login succeeded.
bool handleLogin(const ConnPtr& conn, const std::string& username);

// Handle one command from a logged-in user `me`.
// Returns false when the client should be disconnected (QUIT), else true.
bool handleCommand(const ConnPtr& conn, const std::string& me, const std::string& line);

// Remove `username` from the online list (called when the client leaves).
void logoutUser(const std::string& username);

// Names of everyone currently online (sorted alphabetically).
std::vector<std::string> getOnlineUsers();

#endif // COMMANDS_H
