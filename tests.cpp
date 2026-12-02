// =====================================================================
// tests.cpp  -  UNIT TESTS
// =====================================================================
//
// Run:  make test
//
// No test framework is used - just a small check() function that prints
// PASS or FAIL for each test, and a summary at the end.
//
// What is tested:
//   1. String helpers           (common.h)
//   2. Message file format      (storage.cpp)
//   3. Storage + persistence    (storage.cpp)
//   4. Server command handling  (commands.cpp) - WITHOUT a real network:
//      socketpair() gives us two connected sockets inside one process.
//      We pass one end to handleCommand() as if it were a client, and
//      read the server's replies from the other end.
//   5. Concurrency              - many threads at once, checks the mutexes.
//
// The tests use their own files (test_users.txt, test_messages.txt) so
// they never touch the real users.txt / messages.txt.
// =====================================================================

#include "common.h"
#include "commands.h"
#include "storage.h"

#include <sys/socket.h>   // socketpair()
#include <sys/time.h>     // timeval
#include <unistd.h>       // close()

#include <cstdio>         // std::remove
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

static int passed = 0;
static int failed = 0;

// Print PASS/FAIL for one condition.
static void check(bool condition, const std::string& name) {
    if (condition) { passed++; std::cout << "  PASS  " << name << "\n"; }
    else           { failed++; std::cout << "  FAIL  " << name << "\n"; }
}

// Does `text` contain `part`?
static bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// Create a fresh users file and an empty messages file, then load them.
static void resetStorage() {
    std::ofstream users("test_users.txt");
    users << "alice\nbob\ncarol\ndave\neve\n";
    users.close();
    std::remove("test_messages.txt");
    initStorage("test_users.txt", "test_messages.txt");
}

// A fake client connection: server[] end goes to handleCommand(),
// client[] end is where we read the replies.
struct FakeClient {
    int serverEnd;
    int clientEnd;
};

static FakeClient makeFakeClient() {
    int fds[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
    // If a reply never arrives, give up after 1 second instead of hanging.
    timeval timeout{1, 0};
    setsockopt(fds[1], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return FakeClient{fds[0], fds[1]};
}

static std::string readReply(const FakeClient& c) {
    std::string line;
    if (!recvLine(c.clientEnd, line)) return "<no reply>";
    return line;
}

// ---------------------------------------------------------------------
static void testStringHelpers() {
    std::cout << "\n[1] String helpers\n";
    std::string first, rest;

    splitFirstWord("SEND bob hi there", first, rest);
    check(first == "SEND" && rest == "bob hi there", "splitFirstWord splits off the first word");

    splitFirstWord("LIST", first, rest);
    check(first == "LIST" && rest == "", "splitFirstWord with a single word");

    splitFirstWord("   sendmessage    bob   hello  ", first, rest);
    check(first == "sendmessage" && rest == "bob   hello", "splitFirstWord ignores extra spaces");

    check(trim("  hi \r\n") == "hi", "trim removes surrounding whitespace");
    check(trim("    ") == "", "trim of only spaces gives empty string");
}

// ---------------------------------------------------------------------
static void testMessageFormat() {
    std::cout << "\n[2] Message file format\n";
    Message m{"alice", "bob", true, "hello | with a pipe"};
    std::string line = formatMessage(m);
    check(line == "alice|bob|1|hello | with a pipe", "formatMessage produces from|to|unread|text");

    Message back;
    bool ok = parseMessage(line, back);
    check(ok && back.from == "alice" && back.to == "bob" && back.unread &&
          back.text == "hello | with a pipe", "parseMessage reverses formatMessage (pipe in text is safe)");

    check(!parseMessage("garbage line", back), "parseMessage rejects a line with no separators");
    check(!parseMessage("alice|bob|x|hi", back), "parseMessage rejects a bad unread flag");
}

// ---------------------------------------------------------------------
static void testStorage() {
    std::cout << "\n[3] Storage and persistence\n";
    resetStorage();

    check(isValidUser("alice"), "alice is a valid user");
    check(!isValidUser("mallory"), "mallory is NOT a valid user");

    saveMessage("alice", "bob", "hello bob", true);     // bob was offline
    saveMessage("bob", "alice", "hi alice", false);
    saveMessage("alice", "carol", "hey carol", false);

    check(getConversation("alice", "bob").size() == 2, "conversation alice<->bob has 2 messages");
    check(getConversation("bob", "alice").size() == 2, "conversation works in both directions");

    std::vector<Message> unread = takeUnreadMessages("bob");
    check(unread.size() == 1 && unread[0].text == "hello bob", "bob has 1 unread message");
    check(takeUnreadMessages("bob").empty(), "unread messages are only delivered once");

    // Reload from disk, as if the server restarted.
    initStorage("test_users.txt", "test_messages.txt");
    check(getConversation("alice", "bob").size() == 2, "messages survive a restart (persistence)");
    check(takeUnreadMessages("bob").empty(), "the 'read' flag also survives a restart");

    check(deleteConversation("alice", "bob") == 2, "deleteConversation removes 2 messages");
    check(getConversation("alice", "bob").empty(), "conversation alice<->bob is now empty");
    check(getConversation("alice", "carol").size() == 1, "other conversations are untouched");

    initStorage("test_users.txt", "test_messages.txt");
    check(getConversation("alice", "bob").empty(), "deletion is saved to disk");
}

// ---------------------------------------------------------------------
static void testCommands() {
    std::cout << "\n[4] Server command handling (using socketpair)\n";
    resetStorage();

    FakeClient alice = makeFakeClient();
    FakeClient alice2 = makeFakeClient();
    FakeClient bob = makeFakeClient();
    FakeClient stranger = makeFakeClient();

    // --- login ---
    check(handleLogin(alice.serverEnd, "alice"), "alice can log in");
    check(contains(readReply(alice), "OK Welcome"), "alice gets a welcome message");
    check(readReply(alice) == "INFO No unread messages.", "alice has no unread messages");

    check(!handleLogin(alice2.serverEnd, "alice"), "a second 'alice' session is rejected");
    check(contains(readReply(alice2), "already logged in"), "duplicate login gets an error");

    check(!handleLogin(stranger.serverEnd, "mallory"), "unknown user cannot log in");
    check(contains(readReply(stranger), "ERR Unknown user"), "unknown user gets an error");

    // --- send to an offline user ---
    handleCommand(alice.serverEnd, "alice", "SEND bob are you there?");
    check(contains(readReply(alice), "offline"), "sending to offline bob says 'offline'");

    // --- bob logs in and gets the unread message ---
    check(handleLogin(bob.serverEnd, "bob"), "bob can log in");
    readReply(bob);   // welcome line
    check(contains(readReply(bob), "1 unread"), "bob is told he has 1 unread message");
    check(readReply(bob) == "MSG alice are you there?", "bob receives the offline message at login");

    // --- real-time delivery ---
    handleCommand(alice.serverEnd, "alice", "SEND bob live message");
    check(readReply(bob) == "MSG alice live message", "bob receives alice's message in real time");
    check(contains(readReply(alice), "delivered"), "alice gets a delivery confirmation");

    // --- errors ---
    handleCommand(alice.serverEnd, "alice", "SEND mallory hi");
    check(contains(readReply(alice), "ERR"), "sending to an invalid user gives an error");
    handleCommand(alice.serverEnd, "alice", "GET mallory");
    check(contains(readReply(alice), "ERR"), "getmessages with an invalid user gives an error");
    handleCommand(alice.serverEnd, "alice", "DELETE mallory");
    check(contains(readReply(alice), "ERR"), "deletemessages with an invalid user gives an error");

    // --- user list ---
    handleCommand(alice.serverEnd, "alice", "LIST");
    std::string list = readReply(alice);
    check(contains(list, "alice") && contains(list, "bob") && contains(list, "(2)"),
          "getuserlist shows alice and bob");

    // --- history ---
    handleCommand(alice.serverEnd, "alice", "GET bob");
    check(contains(readReply(alice), "2 message(s)"), "getmessages header says 2 messages");
    check(readReply(alice) == "INFO alice -> bob: are you there?", "first history line is correct");
    check(readReply(alice) == "INFO alice -> bob: live message", "second history line is correct");
    check(readReply(alice) == "INFO --- end ---", "history ends with an end marker");

    // --- delete ---
    handleCommand(alice.serverEnd, "alice", "DELETE bob");
    check(contains(readReply(alice), "Deleted 2"), "deletemessages deletes 2 messages");
    handleCommand(alice.serverEnd, "alice", "GET bob");
    check(contains(readReply(alice), "No messages"), "history is empty after delete");

    // --- quit / logout ---
    check(!handleCommand(alice.serverEnd, "alice", "QUIT"), "QUIT tells the server to disconnect");
    readReply(alice);  // "OK Goodbye!"
    logoutUser("alice");
    std::vector<std::string> online = getOnlineUsers();
    check(online.size() == 1 && online[0] == "bob", "after logout only bob is online");

    handleCommand(bob.serverEnd, "bob", "DANCE");
    check(contains(readReply(bob), "Unknown command"), "unknown command gives an error");

    logoutUser("bob");
    for (FakeClient c : {alice, alice2, bob, stranger}) {
        close(c.serverEnd);
        close(c.clientEnd);
    }
}

// ---------------------------------------------------------------------
static void testConcurrency() {
    std::cout << "\n[5] Concurrency\n";
    resetStorage();

    // 5 threads each save 100 messages at the same time. If the storage
    // mutex were missing, the vector could be corrupted or lose messages.
    std::vector<std::thread> threads;
    for (int t = 0; t < 5; t++) {
        threads.push_back(std::thread([]() {
            for (int i = 0; i < 100; i++) saveMessage("alice", "bob", "msg", true);
        }));
    }
    for (std::thread& t : threads) t.join();
    check(getConversation("alice", "bob").size() == 500, "500 concurrent saves -> exactly 500 messages");

    initStorage("test_users.txt", "test_messages.txt");
    check(getConversation("alice", "bob").size() == 500, "all 500 messages were written to disk");

    // 5 clients try to log in as "carol" at the same moment. Only ONE may win.
    std::vector<FakeClient> clients;
    for (int i = 0; i < 5; i++) clients.push_back(makeFakeClient());
    int successes[5] = {0, 0, 0, 0, 0};
    threads.clear();
    for (int i = 0; i < 5; i++) {
        threads.push_back(std::thread([&clients, &successes, i]() {
            successes[i] = handleLogin(clients[i].serverEnd, "carol") ? 1 : 0;
        }));
    }
    for (std::thread& t : threads) t.join();
    int total = 0;
    for (int s : successes) total += s;
    check(total == 1, "5 simultaneous logins as carol -> exactly 1 succeeds");

    logoutUser("carol");
    for (FakeClient c : clients) {
        close(c.serverEnd);
        close(c.clientEnd);
    }
}

// ---------------------------------------------------------------------
int main() {
    std::cout << "Running unit tests...\n";
    testStringHelpers();
    testMessageFormat();
    testStorage();
    testCommands();
    testConcurrency();

    std::remove("test_users.txt");
    std::remove("test_messages.txt");

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
