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
//     3. Loop:
//          - join() client threads that have finished   (reapFinishedThreads)
//          - select() waits (max 1 second) for EITHER
//              * a new client connecting, or
//              * the operator typing on the server keyboard.
//            New client -> accept() it and start ONE NEW THREAD for it.
//     4. When stop is requested: send "SHUTDOWN" to every client, shut
//        their sockets down, and join() (wait for) every client thread.
//
//   one thread per client  (clientThread):
//     read the LOGIN line, then read commands forever and pass each one
//     to handleCommand() in commands.cpp, until the client quits or
//     disconnects. Then remove the user from the online list.
//
// WHY select() WITH A 1-SECOND TIMEOUT?
//   accept() on its own would block forever, so we could never notice
//   that Ctrl+C was pressed or that a client thread has finished.
//   select() returns at least once per second, letting the loop re-check
//   the `stopRequested` flag and reap finished threads.
//
// SIGNALS
//   SIGINT (Ctrl+C) / SIGTERM -> onSignal() just sets a flag. A signal
//   handler may interrupt the program at ANY instruction, so it must not
//   lock mutexes or send data (it could deadlock). The main loop sees
//   the flag and does the real shutdown work safely.
//   Client threads BLOCK these two signals, so they are always delivered
//   to the main thread, where they interrupt select() at once.
//   SIGPIPE -> ignored, so writing to a dead client can't kill the server.
// =====================================================================

#include "common.h"
#include "commands.h"
#include "storage.h"

#include <arpa/inet.h>     // inet_ntoa(), htons(), htonl()
#include <netinet/in.h>    // sockaddr_in, INADDR_ANY
#include <pthread.h>       // pthread_sigmask()
#include <sys/select.h>    // select(), fd_set
#include <sys/socket.h>    // socket(), bind(), listen(), accept(), shutdown()
#include <unistd.h>        // close(), STDIN_FILENO

#include <csignal>         // sigaction(), sigset_t, sig_atomic_t
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

// Set to 1 by the signal handler (or by typing "quit"). "volatile
// sig_atomic_t" is the type C/C++ guarantee is safe to write from a handler.
static volatile sig_atomic_t stopRequested = 0;

// Every open client connection (logged in or not), so we can notify and
// close them all at shutdown. Protected by connMutex, which is always
// taken on its own (never together with another lock).
static std::set<ConnPtr> connections;
static std::mutex connMutex;

// Client threads that have finished but have not been join()ed yet - the
// thread version of a "zombie" process. Each client thread adds its own id
// as its very last action; the main loop joins them. Protected by
// finishedMutex (also always taken on its own).
static std::vector<std::thread::id> finishedThreads;
static std::mutex finishedMutex;

// ---------------------------------------------------------------------
static void onSignal(int) {
    stopRequested = 1;
}

// ---------------------------------------------------------------------
// clientThread: runs in its own thread, one per connected client.
// `conn` is a shared_ptr, so this thread keeps the Connection alive.
// ---------------------------------------------------------------------
static void clientThread(ConnPtr conn) {
    std::string line;
    std::string me;    // username, stays empty until login succeeds

    // Step 1: the first line must be "LOGIN <username>".
    if (recvLine(conn->fd, line)) {
        std::string command, username;
        splitFirstWord(line, command, username);
        if (command == "LOGIN") {
            if (handleLogin(conn, username)) me = username;
        } else {
            sendTo(conn, "ERR You must log in first.");
        }
    }

    // Step 2: if logged in, handle commands until QUIT or disconnect.
    // recvLine() returns false when the client closes the connection
    // (normal exit, Ctrl+C on the client, or even `kill -9`), or when the
    // server shut the socket down, so the user is always removed from
    // the online list.
    if (!me.empty()) {
        while (recvLine(conn->fd, line)) {
            if (!handleCommand(conn, me, line)) break;   // false = QUIT
        }
        logoutUser(me);
    }

    // Step 3: forget this connection. The socket itself is closed by
    // ~Connection() when the LAST shared_ptr to it is dropped: normally
    // at conn.reset() below, or a moment later if another thread is still
    // in the middle of sending to it.
    {
        std::lock_guard<std::mutex> lock(connMutex);
        connections.erase(conn);
    }
    conn.reset();

    // Step 4: tell the main thread we are finished, so it can join() us.
    std::lock_guard<std::mutex> lock(finishedMutex);
    finishedThreads.push_back(std::this_thread::get_id());
}

// ---------------------------------------------------------------------
// startClientThread: start clientThread(conn) with SIGINT and SIGTERM
// BLOCKED in the new thread.
//
// Every thread has its own "signal mask" (the signals it refuses to
// receive), and a new thread copies the mask of the thread that creates
// it. So we block the two signals in main, create the thread, and then
// restore main's mask. The kernel delivers a process-wide signal to a
// thread that does not block it - now that can only be the main thread,
// so Ctrl+C always interrupts the main thread's select() immediately.
// ---------------------------------------------------------------------
static std::thread startClientThread(const ConnPtr& conn) {
    sigset_t stopSignals, oldMask;
    sigemptyset(&stopSignals);
    sigaddset(&stopSignals, SIGINT);
    sigaddset(&stopSignals, SIGTERM);

    pthread_sigmask(SIG_BLOCK, &stopSignals, &oldMask);   // block in main...
    std::thread t(clientThread, conn);                     // ...new thread inherits it
    pthread_sigmask(SIG_SETMASK, &oldMask, nullptr);       // unblock in main again
    return t;
}

// ---------------------------------------------------------------------
// reapFinishedThreads: join() every client thread that has finished.
//
// A thread that has ended but was never joined still holds its stack
// (8 MB of address space by default) and its kernel bookkeeping, just
// like a zombie process waiting for its parent to call waitpid().
// join() is the thread version of waitpid(): wait for it to end, then
// release everything it held.
// ---------------------------------------------------------------------
static void reapFinishedThreads(std::map<std::thread::id, std::thread>& threads) {
    std::vector<std::thread::id> done;
    {
        std::lock_guard<std::mutex> lock(finishedMutex);
        done.swap(finishedThreads);          // take the whole list, leave it empty
    }
    for (const std::thread::id& id : done) {
        auto it = threads.find(id);
        if (it == threads.end()) continue;
        it->second.join();                   // returns at once: the thread is on its last line
        threads.erase(it);
    }
}

// ---------------------------------------------------------------------
int main() {
    // ---- signals ----
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);         // block no extra signals while the handler runs
    sa.sa_flags = 0;                  // no SA_RESTART: interrupted calls return EINTR
    sigaction(SIGINT, &sa, nullptr);  // Ctrl+C
    sigaction(SIGTERM, &sa, nullptr); // `kill <pid>`
    signal(SIGPIPE, SIG_IGN);         // don't die when a client vanishes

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

    // Running client threads, by id. Only the main thread touches this.
    std::map<std::thread::id, std::thread> threads;
    bool watchKeyboard = true;          // becomes false if stdin is closed

    // ---- main loop ----
    while (!stopRequested) {
        reapFinishedThreads(threads);   // first, so it also runs after a timeout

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
            ConnPtr conn = std::make_shared<Connection>(clientFd);   // sets the send timeout
            {
                // Register BEFORE starting the thread, so a shutdown that
                // happens right now still knows about this socket.
                std::lock_guard<std::mutex> lock(connMutex);
                connections.insert(conn);
            }
            std::thread t = startClientThread(conn);
            std::thread::id id = t.get_id();
            threads[id] = std::move(t);   // std::thread can't be copied, only moved
        }
    }

    // ---- graceful shutdown ----
    logEvent("Shutting down. Notifying all clients...");
    close(listenFd);                     // stop accepting new clients

    // Copy the list, then send WITHOUT holding connMutex: sending to a
    // client that stopped reading can take up to SEND_TIMEOUT_MS, and
    // exiting client threads need connMutex to remove themselves.
    std::vector<ConnPtr> open;
    {
        std::lock_guard<std::mutex> lock(connMutex);
        open.assign(connections.begin(), connections.end());
    }
    for (const ConnPtr& conn : open) {
        sendTo(conn, "SHUTDOWN Server shutting down...");
        // shutdown() (not close()) wakes up the client thread that is
        // blocked in recv() on this socket; that thread then cleans up.
        // The socket is closed when the last ConnPtr to it is dropped.
        shutdown(conn->fd, SHUT_RDWR);
    }
    open.clear();                        // drop our references

    for (auto& entry : threads) {
        entry.second.join();             // wait for every client thread to finish
    }
    logEvent("All clients disconnected. Messages are saved in messages.txt. Bye!");
    return 0;
}
