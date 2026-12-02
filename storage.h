// =====================================================================
// storage.h  -  DATABASE (flat-file storage) interface
// =====================================================================
//
// The server keeps two files on disk:
//
//   users.txt     one valid username per line (who is allowed to log in)
//   messages.txt  every message ever sent, one per line, in this format:
//
//                     from|to|unread|text
//                     alice|bob|1|hello bob, are you there?
//
//                 unread = 1  -> receiver has NOT seen it yet (was offline)
//                 unread = 0  -> already delivered / seen
//
// The text is the LAST field, so a '|' inside a message is safe: we only
// split on the first three '|' characters.
//
// All functions here are THREAD-SAFE: they lock a mutex internally
// (see storage.cpp), so many client threads can call them at once.
// =====================================================================

#ifndef STORAGE_H
#define STORAGE_H

#include <string>
#include <vector>

// One chat message.
struct Message {
    std::string from;     // who sent it
    std::string to;       // who receives it
    bool unread;          // true = receiver has not seen it yet
    std::string text;     // the message itself
};

// Load users.txt and messages.txt into memory. Call ONCE at server start,
// before any threads are created. Returns false if users.txt can't be read.
bool initStorage(const std::string& usersFile, const std::string& messagesFile);

// Is `name` listed in users.txt?
bool isValidUser(const std::string& name);

// Store a new message (in memory AND on disk).
void saveMessage(const std::string& from, const std::string& to,
                 const std::string& text, bool unread);

// All messages between users a and b, in both directions, oldest first.
std::vector<Message> getConversation(const std::string& a, const std::string& b);

// Delete all messages between a and b (both directions). Returns how many.
int deleteConversation(const std::string& a, const std::string& b);

// Return every unread message sent TO `user`, and mark them as read.
// Used at login time to show messages that arrived while offline.
std::vector<Message> takeUnreadMessages(const std::string& user);

// Convert a Message to/from one line of messages.txt.
// These do not touch any shared data, so they are easy to unit-test.
std::string formatMessage(const Message& m);
bool parseMessage(const std::string& line, Message& m);

#endif // STORAGE_H
