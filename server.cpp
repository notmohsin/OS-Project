// =====================================================================
// server.cpp  -  SERVER: sockets, THREADING, and SIGNAL handling
// =====================================================================
//
// Run:   ./server
// Stop:  press Ctrl+C, or type "quit" and press Enter in the server window.
//
// HOW IT WORKS
//   main thread:
//     1. Load users.txt / messages.txt                 (storage.cpp)
//     2. Create a listening TCP socket on PORT          (common.h)
//     3. Loop: select() waits (max 1 second) for EITHER
//          - a new client connecting, or
//          - the operator typing on the server keyboard.
//        New client -> accept() it and start ONE NEW THREAD for it.
//     4. When stop is requested: send "SHUTDOWN" to every client, close
//        their sockets, and join() (wait for) every client thread.
//
//   one thread per client  (clientThread):
//     read the LOGIN line, then read commands forever and pass each one
//     to handleCommand() in commands.cpp, until the client quits or
//     disconnects. Then remove the user from the online list.
//
// WHY select() WITH A 1-SECOND TIMEOUT?
//   accept() on its own would block forever, so we could never notice
//   that Ctrl+C was pressed. select() returns at least once per second,
//   letting the loop re-check the `stopRequested` flag.
//
// SIGNALS
//   SIGINT (Ctrl+C) / SIGTERM -> onSignal() just sets a flag. A signal
//   handler may interrupt the program at ANY instruction, so it must not
//   lock mutexes or send data (it could deadlock). The main loop sees
//   the flag and does the real shutdown work safely.
//   SIGPIPE -> ignored, so writing to a dead client can't kill the server.
// =====================================================================

#include "common.h"
#include "commands.h"
#include "storage.h"

#include <arpa/inet.h>     // inet_ntoa(), htons(), htonl()
#include <netinet/in.h>    // sockaddr_in, INADDR_ANY
#include <sys/select.h>    // select(), fd_set
#include <sys/socket.h>    // socket(), bind(), listen(), accept(), shutdown()
#include <unistd.h>        // close(), STDIN_FILENO

#include <csignal>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

// Set to 1 by the signal handler (or by typing "quit"). "volatile
// sig_atomic_t" is the type C/C++ guarantee is safe to write from a handler.
static volatile sig_atomic_t stopRequested = 0;

// Every open client socket (logged in or not), so we can notify and close
// them all at shutdown. Protected by connMutex.
static std::set<int> connections;
static std::mutex connMutex;

// ---------------------------------------------------------------------
static void onSignal(int) {
    stopRequested = 1;
}

// ---------------------------------------------------------------------
// clientThread: runs in its own thread, one per connected client.
// ---------------------------------------------------------------------
static void clientThread(int fd) {
    std::string line;
    std::string me;    // username, stays empty until login succeeds

    // Step 1: the first line must be "LOGIN <username>".
    if (recvLine(fd, line)) {
        std::string command, username;
        splitFirstWord(line, command, username);
        if (command == "LOGIN") {
            if (handleLogin(fd, username)) me = username;
        } else {
            sendTo(fd, "ERR You must log in first.");
        }
    }

    // Step 2: if logged in, handle commands until QUIT or disconnect.
    // recvLine() returns false when the client closes the connection
    // (normal exit, Ctrl+C on the client, or even `kill -9`), so the user
    // is always removed from the online list.
    if (!me.empty()) {
        while (recvLine(fd, line)) {
            if (!handleCommand(fd, me, line)) break;   // false = QUIT
        }
        logoutUser(me);
    }

    // Step 3: forget this socket and close it.
    {
        std::lock_guard<std::mutex> lock(connMutex);
        connections.erase(fd);
    }
    close(fd);
}

// ---------------------------------------------------------------------
int main() {
    // ---- signals ----
    signal(SIGINT, onSignal);      // Ctrl+C
    signal(SIGTERM, onSignal);     // `kill <pid>`
    signal(SIGPIPE, SIG_IGN);      // don't die when a client vanishes

    // ---- storage ----
    if (!initStorage("users.txt", "messages.txt")) {
        std::cerr << "Error: could not read users.txt (run the server from the project folder)\n";
        return 1;
    }

    // ---- listening socket ----
    int listenFd = socket(AF_INET, SOCK_STREAM, 0);   // TCP socket
    if (listenFd < 0) { perror("socket"); return 1; }

    // SO_REUSEADDR lets us restart the server immediately; without it
    // bind() fails with "Address already in use" for ~1 minute.
    int yes = 1;
    setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);   // accept connections on ANY network card
    addr.sin_port = htons(PORT);                // htons = convert to network byte order

    if (bind(listenFd, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    if (listen(listenFd, 16) < 0) { perror("listen"); return 1; }

    logEvent("Server listening on port " + std::to_string(PORT) +
             ". Press Ctrl+C or type 'quit' to stop.");

    std::vector<std::thread> threads;   // so we can join() them at shutdown
    bool watchKeyboard = true;          // becomes false if stdin is closed

    // ---- main loop ----
    while (!stopRequested) {
        // Tell select() which file descriptors we care about.
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(listenFd, &readSet);                       // new connections
        if (watchKeyboard) FD_SET(STDIN_FILENO, &readSet); // server keyboard

        timeval timeout;
        timeout.tv_sec = 1;          // wake up at least once per second
        timeout.tv_usec = 0;

        int ready = select(listenFd + 1, &readSet, nullptr, nullptr, &timeout);
        if (ready <= 0) continue;    // timeout, or interrupted by Ctrl+C -> re-check flag

        // (a) The operator typed something in the server window.
        if (watchKeyboard && FD_ISSET(STDIN_FILENO, &readSet)) {
            std::string cmd;
            if (!std::getline(std::cin, cmd)) {
                watchKeyboard = false;               // stdin closed: stop watching it
            } else if (trim(cmd) == "quit") {
                stopRequested = 1;
            } else if (trim(cmd) == "users") {       // handy during the demo
                std::vector<std::string> names = getOnlineUsers();
                std::string list;
                for (const std::string& n : names) list += n + " ";
                logEvent("Online: " + list);
            }
        }

        // (b) A new client is connecting.
        if (FD_ISSET(listenFd, &readSet)) {
            sockaddr_in clientAddr{};
            socklen_t len = sizeof(clientAddr);
            int clientFd = accept(listenFd, (sockaddr*)&clientAddr, &len);
            if (clientFd < 0) continue;

            logEvent(std::string("New connection from ") + inet_ntoa(clientAddr.sin_addr));
            {
                // Register BEFORE starting the thread, so a shutdown that
                // happens right now still knows about this socket.
                std::lock_guard<std::mutex> lock(connMutex);
                connections.insert(clientFd);
            }
            threads.push_back(std::thread(clientThread, clientFd));
        }
    }

    // ---- graceful shutdown ----
    logEvent("Shutting down. Notifying all clients...");
    {
        std::lock_guard<std::mutex> lock(connMutex);
        for (int fd : connections) {
            sendTo(fd, "SHUTDOWN Server shutting down...");
            // shutdown() (not close()) wakes up the client thread that is
            // blocked in recv() on this socket; that thread then cleans up
            // and close()s the socket itself.
            shutdown(fd, SHUT_RDWR);
        }
    }
    close(listenFd);

    for (std::thread& t : threads) {
        t.join();                    // wait for every client thread to finish
    }
    logEvent("All clients disconnected. Messages are saved in messages.txt. Bye!");
    return 0;
}
