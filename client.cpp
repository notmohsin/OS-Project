// =====================================================================
// client.cpp  -  CLIENT: command-line interface + receiver thread
// =====================================================================
//
// Run:  ./client          then type:   connect <server IP> <username>
//                         e.g.         connect 127.0.0.1 alice
//
// Commands once connected:
//   sendmessage <user> <message>   send a message
//   getmessages <user>             show all messages with <user>
//   deletemessages <user>          delete all messages with <user>
//   getuserlist                    show who is online
//   shutdown                       disconnect and exit
//   help                           show this list
//
// WHY TWO THREADS?
//   The client must do two things AT THE SAME TIME:
//     - main thread      waits for the user to type a command (getline)
//     - receiver thread  waits for lines from the server (recvLine)
//   If we only had one thread, a message from a friend could not appear
//   while we're sitting at the prompt waiting for keyboard input.
//
//   Only the main thread WRITES to the socket and only the receiver thread
//   READS from it, so the socket itself needs no mutex. But BOTH threads
//   print to the screen, so printing is protected by `printMutex`.
//
// The client stores NOTHING on disk - all history lives on the server.
// =====================================================================

#include "common.h"

#include <arpa/inet.h>     // inet_pton(), htons()
#include <netinet/in.h>    // sockaddr_in
#include <sys/socket.h>    // socket(), connect(), shutdown()
#include <unistd.h>        // close()

#include <atomic>
#include <cstdlib>         // exit()
#include <iostream>
#include <mutex>
#include <thread>

static std::mutex printMutex;              // so the two threads don't mix output
static std::atomic<bool> quitting(false);  // true once the user typed "shutdown"

// ---------------------------------------------------------------------
// printLine: print one line, then redraw the "> " prompt.
// The leading '\r' moves the cursor to the start of the line so an
// incoming message overwrites the "> " prompt instead of appearing after it.
// ---------------------------------------------------------------------
static void printLine(const std::string& text) {
    std::lock_guard<std::mutex> lock(printMutex);
    std::cout << "\r" << text << "\n> " << std::flush;
}

static void printPrompt() {
    std::lock_guard<std::mutex> lock(printMutex);
    std::cout << "> " << std::flush;
}

// ---------------------------------------------------------------------
// endProcess: called by the RECEIVER thread to end the whole program.
//
// Why _exit() and not exit()? The main thread is blocked inside getline()
// and, while blocked, it holds the internal lock of stdin. Normal exit()
// tries to clean up all stdio streams, waits for that same lock, and the
// client hangs until the user presses Enter (we saw this in testing).
// _exit() ends the process immediately without that cleanup. We flush
// our output first so nothing printed is lost.
// ---------------------------------------------------------------------
static void endProcess() {
    std::cout.flush();
    _exit(0);
}

static void printHelp() {
    printLine("Commands:\n"
              "  sendmessage <user> <message>\n"
              "  getmessages <user>\n"
              "  deletemessages <user>\n"
              "  getuserlist\n"
              "  shutdown");
}

// ---------------------------------------------------------------------
// receiverThread: runs in the background, prints whatever the server sends.
// ---------------------------------------------------------------------
static void receiverThread(int fd) {
    std::string line;
    while (recvLine(fd, line)) {
        std::string type, rest;
        splitFirstWord(line, type, rest);

        if (type == "MSG") {                         // MSG <sender> <text>
            std::string sender, text;
            splitFirstWord(rest, sender, text);
            printLine("Message from " + sender + ": " + text);
        } else if (type == "SHUTDOWN") {             // server is going away
            {
                std::lock_guard<std::mutex> lock(printMutex);
                std::cout << "\r" << rest << "\nDisconnected." << std::endl;
            }
            endProcess();
        } else if (type == "ERR") {
            printLine("Error: " + rest);
        } else {                                     // OK and INFO: just show the text
            printLine(rest);
        }
    }

    // recvLine() failed -> the connection is gone.
    if (quitting) return;          // we closed it ourselves; main thread is exiting
    {
        std::lock_guard<std::mutex> lock(printMutex);
        std::cout << "\rLost connection to the server." << std::endl;
    }
    // We end the process from HERE because the main thread is stuck inside
    // getline() waiting for the keyboard, and nothing can wake it up.
    endProcess();
}

// ---------------------------------------------------------------------
// connectAndLogin: open a TCP connection and log in.
// Returns the socket fd on success, -1 if the server can't be reached.
// If the server REJECTS the username, the client exits (as the spec says).
// ---------------------------------------------------------------------
static int connectAndLogin(std::string ip, const std::string& username) {
    if (ip == "localhost") ip = "127.0.0.1";

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {   // text IP -> binary
        std::cout << "Invalid IP address: " << ip << std::endl;
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        std::cout << "Could not connect to " << ip << ":" << PORT
                  << " (is the server running? firewall?)" << std::endl;
        if (fd >= 0) close(fd);
        return -1;
    }

    // Send LOGIN and wait for the FIRST reply here, in the main thread.
    // The receiver thread is not started yet, so nobody else is reading.
    std::string reply;
    if (!sendLine(fd, "LOGIN " + username) || !recvLine(fd, reply)) {
        std::cout << "Server closed the connection." << std::endl;
        close(fd);
        return -1;
    }

    std::string type, text;
    splitFirstWord(reply, type, text);
    if (type != "OK") {
        std::cout << "Login failed: " << text << std::endl;
        close(fd);
        exit(1);
    }
    std::cout << text << std::endl;
    return fd;
}

// ---------------------------------------------------------------------
int main() {
    std::cout << "Messaging client. Type: connect <server IP> <username>" << std::endl;

    int fd = -1;
    std::string line, command, args;

    // ---- Phase 1: not connected yet. Only "connect" is accepted. ----
    while (fd == -1) {
        printPrompt();
        if (!std::getline(std::cin, line)) return 0;     // Ctrl+D
        splitFirstWord(line, command, args);

        if (command == "connect") {
            std::string ip, username;
            splitFirstWord(args, ip, username);
            if (ip.empty() || username.empty()) {
                std::cout << "Usage: connect <server IP> <username>" << std::endl;
            } else {
                fd = connectAndLogin(ip, username);
            }
        } else if (command == "shutdown") {
            return 0;
        } else if (!command.empty()) {
            std::cout << "You are not connected. Use: connect <server IP> <username>" << std::endl;
        }
    }

    // ---- Phase 2: connected. Start the receiver thread. ----
    // detach() = let it run on its own; we never join it because the
    // process ends with exit() / return, which stops all threads.
    std::thread receiver(receiverThread, fd);
    receiver.detach();

    // Main thread: read commands from the keyboard, translate them into
    // protocol lines (see common.h), and send them. Replies are printed
    // by the receiver thread.
    while (true) {
        if (!std::getline(std::cin, line)) line = "shutdown";   // Ctrl+D = shutdown
        splitFirstWord(line, command, args);

        if (command.empty()) {
            printPrompt();
        }
        else if (command == "sendmessage") {
            std::string to, text;
            splitFirstWord(args, to, text);
            if (to.empty() || text.empty()) printLine("Usage: sendmessage <user> <message>");
            else sendLine(fd, "SEND " + to + " " + text);
        }
        else if (command == "getmessages") {
            if (args.empty()) printLine("Usage: getmessages <user>");
            else sendLine(fd, "GET " + args);
        }
        else if (command == "deletemessages") {
            if (args.empty()) printLine("Usage: deletemessages <user>");
            else sendLine(fd, "DELETE " + args);
        }
        else if (command == "getuserlist") {
            sendLine(fd, "LIST");
        }
        else if (command == "shutdown") {
            quitting = true;              // tell the receiver this is on purpose
            sendLine(fd, "QUIT");
            shutdown(fd, SHUT_RDWR);
            close(fd);
            std::lock_guard<std::mutex> lock(printMutex);
            std::cout << "\rDisconnected. Goodbye!" << std::endl;
            return 0;
        }
        else if (command == "help") {
            printHelp();
        }
        else if (command == "connect") {
            printLine("Already connected.");
        }
        else {
            printLine("Unknown command '" + command + "'. Type 'help' for the list.");
        }
    }
}
