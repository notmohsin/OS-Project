// =====================================================================
// common.h  -  NETWORKING helpers shared by the SERVER and the CLIENT
// =====================================================================
//
// Both programs include this file. It contains:
//   1. The port number the server listens on.
//   2. sendLine() / recvLine()  -> send / receive ONE text line over a socket.
//   3. trim() / splitFirstWord() -> tiny string helpers used to parse commands.
//
// ---------------------------------------------------------------------
// OUR PROTOCOL (how client and server talk) - "one line = one message"
// ---------------------------------------------------------------------
// Every message is a single line of text ending in '\n'.
// The FIRST word says what kind of message it is. The rest are arguments.
// The message text (if any) is always LAST, so it may contain spaces.
//
//   Client -> Server                    Server -> Client
//   ----------------                    ----------------
//   LOGIN <user>                        OK <text>          success
//   SEND <user> <message text>          ERR <text>         something failed
//   GET <user>                          INFO <text>        information line
//   DELETE <user>                       MSG <sender> <text> a chat message
//   LIST                                SHUTDOWN <text>    server is stopping
//   QUIT
//
// Example:  alice types  "sendmessage bob hi there"
//           client sends "SEND bob hi there\n"
//           server sends to bob "MSG alice hi there\n"
//           bob's screen shows "Message from alice: hi there"
//
// Functions are marked "inline" so they can live in a header file that is
// included by several .cpp files without causing "multiple definition"
// linker errors.
// =====================================================================

#ifndef COMMON_H
#define COMMON_H

#include <string>
#include <cerrno>          // errno, EINTR
#include <sys/types.h>
#include <sys/socket.h>    // send(), recv()

// The TCP port the server listens on. Change it here and rebuild both programs.
const int PORT = 5555;

// Lines longer than this are treated as garbage and the connection is dropped.
const size_t MAX_LINE = 4096;

// ---------------------------------------------------------------------
// sendLine: send `text` followed by '\n' on socket `fd`.
// Returns true on success, false if the other side has disconnected.
//
// Why the loop? send() is allowed to send only PART of the data
// (e.g. when the socket buffer is full). We keep calling it until all
// bytes are gone.
//
// Why MSG_NOSIGNAL? Writing to a socket whose other end has closed
// normally raises SIGPIPE, which KILLS the whole process. With this flag
// send() just returns -1 instead, and we handle it like any other error.
//
// Timeouts: the server gives every client socket a send timeout
// (SO_SNDTIMEO, see Connection in commands.h). If send() cannot make any
// progress for that long, it returns -1 with errno EAGAIN, and we return
// false here too.
// ---------------------------------------------------------------------
inline bool sendLine(int fd, const std::string& text) {
    std::string data = text + "\n";
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.c_str() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;   // interrupted by a signal: just retry
        if (n <= 0) return false;                // connection is broken
        sent += n;
    }
    return true;
}

// ---------------------------------------------------------------------
// recvLine: read ONE line from socket `fd` into `line` (without the '\n').
// Returns true if a full line was read, false if the connection closed.
//
// Why read one byte at a time? TCP is a STREAM, not a list of messages.
// One recv() might return half a line, or two lines glued together.
// Reading byte-by-byte until '\n' is the simplest correct way to split
// the stream back into lines. It is slower, but our messages are tiny.
// ---------------------------------------------------------------------
inline bool recvLine(int fd, std::string& line) {
    line.clear();
    char c;
    while (true) {
        ssize_t n = recv(fd, &c, 1, 0);
        if (n < 0 && errno == EINTR) continue;   // interrupted by a signal: just retry
        if (n <= 0) return false;                // 0 = other side closed, <0 = error
        if (c == '\n') return true;              // end of the line
        if (c != '\r') line += c;                // ignore Windows-style '\r'
        if (line.size() > MAX_LINE) return false;
    }
}

// ---------------------------------------------------------------------
// trim: remove spaces/tabs/newlines from the start and end of a string.
//   trim("  hello  ")  ->  "hello"
// ---------------------------------------------------------------------
inline std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

// ---------------------------------------------------------------------
// splitFirstWord: split "word the rest of it" into
//   first = "word"   and   rest = "the rest of it"
// Used everywhere to parse commands:
//   "SEND bob hi there" -> first="SEND", rest="bob hi there"
//   then "bob hi there" -> first="bob",  rest="hi there"
// ---------------------------------------------------------------------
inline void splitFirstWord(const std::string& text, std::string& first, std::string& rest) {
    std::string t = trim(text);
    size_t space = t.find(' ');
    if (space == std::string::npos) {   // only one word, nothing after it
        first = t;
        rest = "";
    } else {
        first = t.substr(0, space);
        rest = trim(t.substr(space + 1));
    }
}

#endif // COMMON_H
