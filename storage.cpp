// =====================================================================
// storage.cpp  -  DATABASE: flat-file storage for users and messages
// =====================================================================
//
// DESIGN (kept deliberately simple):
//   - At startup we read the whole messages.txt into a vector in memory.
//   - Reads (getConversation) just look at the vector.
//   - A NEW message is appended to the end of the file (one short write).
//   - A change to OLD messages (delete, mark-as-read) updates the vector
//     and then REWRITES the whole file. That is slow for millions of
//     messages, but simple, easy to explain, and fine for a class demo.
//
// SYNCHRONIZATION:
//   `storageMutex` protects the `messages` vector AND the file.
//   Every function that touches them starts with:
//         std::lock_guard<std::mutex> lock(storageMutex);
//   lock_guard locks the mutex now and unlocks it automatically when the
//   function returns (even on an early return), so we can't forget.
//
//   `validUsers` is only written once in initStorage(), BEFORE any client
//   threads exist. After that it is only read, so it needs no lock.
//
// LOCK RULE (prevents deadlock): storageMutex is level 3 in the lock
// order (see commands.cpp). Callers may already hold onlineMutex, but
// code in this file never takes any other lock while holding
// storageMutex.
// =====================================================================

#include "storage.h"
#include "common.h"      // trim()

#include <algorithm>     // std::find
#include <cstdio>        // std::rename
#include <fstream>       // std::ifstream, std::ofstream
#include <mutex>

// ---- Shared data (private to this file because of "static") ----------
static std::vector<std::string> validUsers;   // from users.txt (read-only after init)
static std::vector<Message> messages;         // all messages, oldest first
static std::string messagesPath;              // e.g. "messages.txt"
static std::mutex storageMutex;               // protects `messages` + the file

// ---------------------------------------------------------------------
// formatMessage: Message -> "from|to|unread|text"
// ---------------------------------------------------------------------
std::string formatMessage(const Message& m) {
    return m.from + "|" + m.to + "|" + (m.unread ? "1" : "0") + "|" + m.text;
}

// ---------------------------------------------------------------------
// parseMessage: "from|to|unread|text" -> Message
// Returns false if the line is badly formed (so we can skip it).
// Only the first three '|' are separators; the text may contain '|'.
// ---------------------------------------------------------------------
bool parseMessage(const std::string& line, Message& m) {
    size_t p1 = line.find('|');
    if (p1 == std::string::npos) return false;
    size_t p2 = line.find('|', p1 + 1);
    if (p2 == std::string::npos) return false;
    size_t p3 = line.find('|', p2 + 1);
    if (p3 == std::string::npos) return false;

    std::string flag = line.substr(p2 + 1, p3 - p2 - 1);
    if (flag != "0" && flag != "1") return false;

    m.from   = line.substr(0, p1);
    m.to     = line.substr(p1 + 1, p2 - p1 - 1);
    m.unread = (flag == "1");
    m.text   = line.substr(p3 + 1);
    return !m.from.empty() && !m.to.empty();
}

// ---------------------------------------------------------------------
// writeAllToDisk: rewrite messages.txt from the in-memory vector.
// CALLER MUST ALREADY HOLD storageMutex.
//
// We write to "messages.txt.tmp" first and then rename() it over the real
// file. rename() is atomic on Linux, so if the server crashes halfway
// through writing, the old messages.txt is still intact.
// ---------------------------------------------------------------------
static void writeAllToDisk() {
    std::string tmpPath = messagesPath + ".tmp";
    std::ofstream out(tmpPath);
    if (!out) return;                      // can't write: keep data in memory only
    for (const Message& m : messages) {
        out << formatMessage(m) << "\n";
    }
    out.close();
    std::rename(tmpPath.c_str(), messagesPath.c_str());
}

// ---------------------------------------------------------------------
// appendToDisk: add ONE message line to the end of messages.txt.
// CALLER MUST ALREADY HOLD storageMutex.
//
// std::ios::app opens the file with O_APPEND: the kernel moves to the
// end of the file before every write, so the line can never overwrite
// existing data. Cost: one short write, however long the history is.
// ---------------------------------------------------------------------
static void appendToDisk(const Message& m) {
    std::ofstream out(messagesPath, std::ios::app);
    if (!out) return;                      // can't write: keep data in memory only
    out << formatMessage(m) << "\n";
}   // <- out is closed here, which hands the data to the kernel

// ---------------------------------------------------------------------
// isBetween: true if message m was exchanged between users a and b
// (in either direction).
// ---------------------------------------------------------------------
static bool isBetween(const Message& m, const std::string& a, const std::string& b) {
    return (m.from == a && m.to == b) || (m.from == b && m.to == a);
}

// ---------------------------------------------------------------------
// initStorage: load both files. Called once by main() before threads start.
// Also clears old data, so the unit tests can call it several times.
// ---------------------------------------------------------------------
bool initStorage(const std::string& usersFile, const std::string& messagesFile) {
    std::lock_guard<std::mutex> lock(storageMutex);
    validUsers.clear();
    messages.clear();
    messagesPath = messagesFile;

    // 1) users.txt: one name per line. Blank lines and lines starting
    //    with '#' are ignored.
    std::ifstream users(usersFile);
    if (!users) return false;
    std::string line;
    while (std::getline(users, line)) {
        line = trim(line);
        if (!line.empty() && line[0] != '#') validUsers.push_back(line);
    }

    // 2) messages.txt: may not exist yet on the very first run - that's OK.
    std::ifstream msgs(messagesFile);
    while (std::getline(msgs, line)) {
        Message m;
        if (parseMessage(line, m)) messages.push_back(m);
    }
    msgs.close();

    // 3) Write the file back out cleanly. This creates messages.txt on the
    //    first run, and drops any broken line (e.g. a half-written last
    //    line if the server was killed in the middle of an append), so
    //    later appends always start on a fresh line.
    writeAllToDisk();
    return !validUsers.empty();
}

// ---------------------------------------------------------------------
// isValidUser: no lock needed - validUsers never changes after init.
// ---------------------------------------------------------------------
bool isValidUser(const std::string& name) {
    return std::find(validUsers.begin(), validUsers.end(), name) != validUsers.end();
}

// ---------------------------------------------------------------------
// saveMessage: add a message to memory and append it to the file.
// ---------------------------------------------------------------------
void saveMessage(const std::string& from, const std::string& to,
                 const std::string& text, bool unread) {
    std::lock_guard<std::mutex> lock(storageMutex);
    Message m;
    m.from = from;
    m.to = to;
    m.unread = unread;
    m.text = text;
    messages.push_back(m);
    appendToDisk(m);
}

// ---------------------------------------------------------------------
// getConversation: copy out every message between a and b.
// We return a COPY so the caller can use it after the lock is released.
// ---------------------------------------------------------------------
std::vector<Message> getConversation(const std::string& a, const std::string& b) {
    std::lock_guard<std::mutex> lock(storageMutex);
    std::vector<Message> result;
    for (const Message& m : messages) {
        if (isBetween(m, a, b)) result.push_back(m);
    }
    return result;
}

// ---------------------------------------------------------------------
// deleteConversation: keep every message that is NOT between a and b.
// ---------------------------------------------------------------------
int deleteConversation(const std::string& a, const std::string& b) {
    std::lock_guard<std::mutex> lock(storageMutex);
    std::vector<Message> kept;
    int deleted = 0;
    for (const Message& m : messages) {
        if (isBetween(m, a, b)) deleted++;
        else kept.push_back(m);
    }
    messages = kept;
    if (deleted > 0) writeAllToDisk();
    return deleted;
}

// ---------------------------------------------------------------------
// takeUnreadMessages: find unread messages for `user`, mark them read,
// save, and return them. Done under ONE lock so no message can be shown
// twice even if two threads call this at the same time.
// ---------------------------------------------------------------------
std::vector<Message> takeUnreadMessages(const std::string& user) {
    std::lock_guard<std::mutex> lock(storageMutex);
    std::vector<Message> result;
    for (Message& m : messages) {           // note: reference, so we can modify m
        if (m.to == user && m.unread) {
            result.push_back(m);
            m.unread = false;
        }
    }
    if (!result.empty()) writeAllToDisk();
    return result;
}
