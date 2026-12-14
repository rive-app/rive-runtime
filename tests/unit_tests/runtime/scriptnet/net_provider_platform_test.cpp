#if defined(WITH_RIVE_SCRIPTNET) &&                                            \
    (defined(__APPLE__) || defined(_WIN32) ||                                  \
     defined(WITH_RIVE_SCRIPTNET_CURL) || defined(SCRIPTNET_TESTS_HOST_ART))

#include "catch.hpp"
#include "rive/scriptnet/net.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Drives the real platform provider (NSURLSession on Apple, WinHTTP on
// Windows, curl where a host links ours, HttpURLConnection on Android from
// scriptnet_android_tests, which hosts the Java VM) against a server on
// 127.0.0.1. The policy refuses http: and IP hosts, so requests go through
// fetch() with a policy-valid https URL and a wrapper provider rewrites them to
// the loopback server before handing them to the platform provider.

using namespace rive;

namespace
{
// The few places sockets differ between BSD and Winsock.
#ifdef _WIN32
using Socket = SOCKET;
using SockLen = int;
constexpr Socket kInvalidSocket = INVALID_SOCKET;

void closeSocket(Socket socket) { closesocket(socket); }

bool readable(Socket socket, int timeoutMs)
{
  WSAPOLLFD fd = {socket, POLLRDNORM, 0};
  return WSAPoll(&fd, 1, timeoutMs) > 0;
}

void setReceiveTimeout(Socket socket, int seconds)
{
  DWORD timeout = (DWORD)seconds * 1000;
  setsockopt(
      socket,
      SOL_SOCKET,
      SO_RCVTIMEO,
      reinterpret_cast<const char*>(&timeout),
      sizeof(timeout));
}

void startSockets()
{
  static bool started = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  (void)started;
}
#else
using Socket = int;
using SockLen = socklen_t;
constexpr Socket kInvalidSocket = -1;

void closeSocket(Socket socket) { close(socket); }

bool readable(Socket socket, int timeoutMs)
{
  pollfd fd = {socket, POLLIN, 0};
  return ::poll(&fd, 1, timeoutMs) > 0;
}

void setReceiveTimeout(Socket socket, int seconds)
{
  timeval timeout = {seconds, 0};
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
}

void startSockets() {}
#endif

// The client may already have given up; don't die of SIGPIPE, on systems
// with the socket option or with the send flag.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

struct CannedResponse
{
  std::string text;
  int delayMs = 0;
  // Sent after text on the same connection, once the test sets tailGate.
  std::string tail;
  std::atomic<bool>* tailGate = nullptr;
  // When set, text goes out this many bytes at a time with a pause between,
  // as a network would bring it, not all at once.
  size_t paceBytes = 0;
  // The connection stays open for the next response, unless the client
  // closes it first.
  bool keepAlive = false;
  // Once sent, the server waits for the client to close the connection.
  bool untilClosed = false;
};

// Serves the canned responses in order, one per connection unless one keeps
// it open, and records each raw request.
class LoopbackServer
{
public:
  explicit LoopbackServer(std::vector<CannedResponse> responses)
      : m_responses(std::move(responses))
  {
    startSockets();
    m_listener = socket(AF_INET, SOCK_STREAM, 0);
#ifndef _WIN32
    int yes = 1;
    setsockopt(m_listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    bind(m_listener, (sockaddr*)&address, sizeof(address));
    listen(m_listener, 4);
    SockLen length = sizeof(address);
    getsockname(m_listener, (sockaddr*)&address, &length);
    m_port = ntohs(address.sin_port);
    m_thread = std::thread([this] { serve(); });
  }

  ~LoopbackServer()
  {
    m_stopping = true;
    m_thread.join();
    closeSocket(m_listener);
  }

  uint16_t port() const { return m_port; }

  // Bytes of the responses' text handed to the sockets so far.
  size_t sent() const { return m_sent; }

  // Whether the client closed a connection an untilClosed response held.
  bool closedByClient() const { return m_closedByClient; }

  std::vector<std::string> requests()
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_requests;
  }

private:
  void serve()
  {
    Socket connection = kInvalidSocket;
    for (const CannedResponse& canned : m_responses)
    {
      std::string request;
      if (connection != kInvalidSocket)
      {
        request = readRequest(connection);
        if (request.empty())
        {
          // The client let the kept connection go.
          closeSocket(connection);
          connection = kInvalidSocket;
        }
      }
      if (connection == kInvalidSocket)
      {
        connection = acceptWithTimeout();
        if (connection == kInvalidSocket)
        {
          return;
        }
#ifdef SO_NOSIGPIPE
        int yes = 1;
        setsockopt(connection, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
        request = readRequest(connection);
      }
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_requests.push_back(request);
      }
      wait(canned.delayMs);
      sendText(connection, canned);
      if (!canned.tail.empty())
      {
        while (!*canned.tailGate && !m_stopping)
        {
          wait(10);
        }
        send(
            connection,
            canned.tail.data(),
            (int)canned.tail.size(),
            kSendFlags);
      }
      if (canned.untilClosed)
      {
        waitForClose(connection);
      }
      if (!canned.keepAlive)
      {
        closeSocket(connection);
        connection = kInvalidSocket;
      }
    }
    if (connection != kInvalidSocket)
    {
      closeSocket(connection);
    }
  }

  // An end of stream or a reset both read as the client having gone.
  void waitForClose(Socket connection)
  {
    char byte;
    while (!m_stopping)
    {
      if (readable(connection, 50) && recv(connection, &byte, 1, 0) <= 0)
      {
        m_closedByClient = true;
        return;
      }
    }
  }

  // Blocks while the client reads no more and the sockets are full.
  void sendText(Socket connection, const CannedResponse& canned)
  {
    const std::string& text = canned.text;
    size_t step = canned.paceBytes > 0 ? canned.paceBytes : text.size();
    for (size_t at = 0; at < text.size() && !m_stopping;)
    {
      size_t count = std::min(step, text.size() - at);
      // A send can take less than it was given.
      auto sent = send(connection, text.data() + at, (int)count, kSendFlags);
      if (sent <= 0)
      {
        return;
      }
      at += (size_t)sent;
      m_sent += (size_t)sent;
      if (canned.paceBytes > 0)
      {
        wait(1);
      }
    }
  }

  void wait(int ms)
  {
    for (int waited = 0; waited < ms && !m_stopping; waited += 10)
    {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

  Socket acceptWithTimeout()
  {
    for (int waited = 0; waited < 5000 && !m_stopping; waited += 50)
    {
      if (readable(m_listener, 50))
      {
        return accept(m_listener, nullptr, nullptr);
      }
    }
    return kInvalidSocket;
  }

  static std::string readRequest(Socket connection)
  {
    setReceiveTimeout(connection, 2);
    std::string request;
    char chunk[4096];
    size_t headerEnd = std::string::npos;
    size_t contentLength = 0;
    while (true)
    {
      if (headerEnd != std::string::npos &&
          request.size() >= headerEnd + 4 + contentLength)
      {
        break;
      }
      auto received = recv(connection, chunk, sizeof(chunk), 0);
      if (received <= 0)
      {
        break;
      }
      request.append(chunk, (size_t)received);
      if (headerEnd == std::string::npos)
      {
        headerEnd = request.find("\r\n\r\n");
        if (headerEnd != std::string::npos)
        {
          std::string lower = request.substr(0, headerEnd);
          std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
          size_t field = lower.find("content-length:");
          if (field != std::string::npos)
          {
            contentLength = (size_t)
                std::strtoul(lower.c_str() + field + 15, nullptr, 10);
          }
        }
      }
    }
    return request;
  }

  std::vector<CannedResponse> m_responses;
  Socket m_listener = kInvalidSocket;
  uint16_t m_port = 0;
  std::atomic<bool> m_stopping{false};
  std::atomic<size_t> m_sent{0};
  std::atomic<bool> m_closedByClient{false};
  std::mutex m_mutex;
  std::vector<std::string> m_requests;
  std::thread m_thread;
};

// Rewrites <any scheme and host>/<path> to the loopback server and forwards to
// the real platform provider.
class LoopbackProvider : public scriptnet::Provider
{
public:
  explicit LoopbackProvider(uint16_t port)
      : m_inner(scriptnet::makePlatformProvider())
      , m_port(port)
  {}

  void start(scriptnet::RequestId id, const scriptnet::HttpRequest& request)
      override
  {
    scriptnet::HttpRequest local = request;
    size_t path = local.url.find('/', std::strlen("https://"));
    local.url = "http://127.0.0.1:" + std::to_string(m_port) +
                (path == std::string::npos ? "/" : local.url.substr(path));
    m_inner->start(id, local);
  }

  void abort(scriptnet::RequestId id) override { m_inner->abort(id); }
  void resume(scriptnet::RequestId id) override { m_inner->resume(id); }

private:
  rcp<scriptnet::Provider> m_inner;
  uint16_t m_port;
};

class RecordingListener : public scriptnet::FetchListener
{
public:
  bool done = false;
  bool ok = false;
  scriptnet::HttpResponse response;
  scriptnet::NetError error;

  void onResponse(scriptnet::HttpResponse&& value) override
  {
    done = true;
    ok = true;
    response = std::move(value);
  }
  void onError(const scriptnet::NetError& value) override
  {
    done = true;
    error = value;
  }
};

// Installs the loopback transport for one test and restores the default.
struct LoopbackNetwork
{
  explicit LoopbackNetwork(uint16_t port)
  {
    scriptnet::setProvider(make_rcp<LoopbackProvider>(port));
    // The server is on loopback, which a transport that checks addresses
    // would refuse.
    scriptnet::NetLimits limits;
    limits.allowLocalAddresses = true;
    scriptnet::setLimits(limits);
  }
  ~LoopbackNetwork()
  {
    scriptnet::cancelAllForOwner(kOwner);
    scriptnet::setProvider(nullptr);
    scriptnet::setLimits(scriptnet::NetLimits());
  }
  static constexpr uint64_t kOwner = 0xA11E0001;
};

// Starts a fetch and polls until it is delivered, or 30 s pass: a
// sanitizer build deep into a long run has needed more than 5 s.
rcp<RecordingListener> fetchAndWait(scriptnet::HttpRequest request)
{
  auto listener = make_rcp<RecordingListener>();
  scriptnet::fetch(LoopbackNetwork::kOwner, std::move(request), listener);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!listener->done && std::chrono::steady_clock::now() < deadline)
  {
    scriptnet::poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return listener;
}

scriptnet::HttpRequest get(const std::string& path)
{
  scriptnet::HttpRequest request;
  request.url = "https://fixture.example.com" + path;
  return request;
}

std::string lowered(std::string value)
{
  std::transform(value.begin(), value.end(), value.begin(), ::tolower);
  return value;
}

// A listener that reads the body as it arrives.
class StreamingListener : public RecordingListener
{
public:
  bool streams() const override { return true; }
};

// Polls until `done` holds, asking it once a turn, or 30 s pass.
template <typename Done> bool pollUntil(Done done)
{
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (;;)
  {
    if (done())
    {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline)
    {
      return false;
    }
    scriptnet::poll();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

// Reads what is left of `id`'s body onto `read`; how it ended.
scriptnet::BodyState readRest(scriptnet::RequestId id, std::string& read)
{
  scriptnet::BodyState state = scriptnet::BodyState::Pending;
  pollUntil([&] {
    std::vector<uint8_t> bytes;
    scriptnet::NetError error;
    state = scriptnet::readBody(id, &bytes, &error);
    read.append(bytes.begin(), bytes.end());
    return state == scriptnet::BodyState::End ||
           state == scriptnet::BodyState::Failed;
  });
  return state;
}
} // namespace

TEST_CASE(
    "the platform provider round-trips a request and its response",
    "[scriptnet][platform]")
{
  LoopbackServer server({{"HTTP/1.1 201 Created\r\n"
                          "Content-Type: text/plain\r\n"
                          "X-Test: yes\r\n"
                          "Content-Length: 5\r\n"
                          "Connection: close\r\n\r\n"
                          "hello"}});
  LoopbackNetwork network(server.port());

  scriptnet::HttpRequest request = get("/items?page=2");
  request.method = "POST";
  request.headers = {{"X-Script", "1"}, {"Content-Type", "text/plain"}};
  request.body = {'p', 'i', 'n', 'g'};
  auto listener = fetchAndWait(std::move(request));

  REQUIRE(listener->done);
  REQUIRE(listener->ok);
  CHECK(listener->response.status == 201);
  CHECK(listener->response.statusText == "Created");
  CHECK(
      std::string(
          listener->response.body.begin(),
          listener->response.body.end()) == "hello");
  bool sawHeader = false;
  for (const scriptnet::HttpHeader& header : listener->response.headers)
  {
    sawHeader = sawHeader ||
                (lowered(header.name) == "x-test" && header.value == "yes");
  }
  CHECK(sawHeader);

  std::vector<std::string> requests = server.requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0].rfind("POST /items?page=2 HTTP/1.1\r\n", 0) == 0);
  CHECK(lowered(requests[0]).find("x-script: 1\r\n") != std::string::npos);
  CHECK(requests[0].substr(requests[0].size() - 4) == "ping");
}

TEST_CASE(
    "the platform provider never stores or sends cookies",
    "[scriptnet][platform]")
{
  LoopbackServer server(
      {{"HTTP/1.1 200 OK\r\n"
        "Set-Cookie: session=secret; Path=/\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n"},
       {"HTTP/1.1 200 OK\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());

  REQUIRE(fetchAndWait(get("/login"))->ok);
  REQUIRE(fetchAndWait(get("/me"))->ok);

  std::vector<std::string> requests = server.requests();
  REQUIRE(requests.size() == 2);
  CHECK(lowered(requests[1]).find("cookie:") == std::string::npos);
  CHECK(requests[1].find("secret") == std::string::npos);
}

TEST_CASE(
    "the platform provider re-checks each redirect against the policy",
    "[scriptnet][platform]")
{
  LoopbackServer server({{"HTTP/1.1 302 Found\r\n"
                          "Location: https://editor.rive.app/api/me\r\n"
                          "Content-Length: 0\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());

  auto listener = fetchAndWait(get("/redirect"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Policy);
  CHECK(
      listener->error.message ==
      "a redirect was refused: Rive's own hosts are not reachable from "
      "scripts");
}

TEST_CASE(
    "the platform provider refuses a redirect to http:",
    "[scriptnet][platform]")
{
  // WinHTTP would keep an https: to http: hop to itself by default; the
  // policy must see it, as on Apple, so the script gets the same refusal.
  LoopbackServer server({{"HTTP/1.1 302 Found\r\n"
                          "Location: http://example.com/\r\n"
                          "Content-Length: 0\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());

  auto listener = fetchAndWait(get("/downgrade"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Policy);
  CHECK(
      listener->error.message ==
      "a redirect was refused: http: URLs are not allowed; use https:");
}

TEST_CASE(
    "the platform provider stops a body over the size limit",
    "[scriptnet][platform]")
{
  LoopbackServer server(
      {{"HTTP/1.1 200 OK\r\n"
        "Content-Length: 100\r\n"
        "Connection: close\r\n\r\n" +
        std::string(100, 'x')}});
  LoopbackNetwork network(server.port());
  scriptnet::NetLimits limits = scriptnet::limits();
  limits.maxResponseBodyBytes = 8;
  scriptnet::setLimits(limits);

  auto listener = fetchAndWait(get("/large"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::TooLarge);
}

TEST_CASE(
    "the platform provider answers a HEAD for a resource over the size limit",
    "[scriptnet][platform]")
{
  // The Content-Length of a HEAD answer describes the resource, which never
  // follows.
  LoopbackServer server({{"HTTP/1.1 200 OK\r\n"
                          "Content-Length: 100\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());
  scriptnet::NetLimits limits = scriptnet::limits();
  limits.maxResponseBodyBytes = 8;
  scriptnet::setLimits(limits);

  scriptnet::HttpRequest request = get("/large");
  request.method = "HEAD";
  auto listener = fetchAndWait(std::move(request));
  REQUIRE(listener->done);
  REQUIRE(listener->ok);
  CHECK(listener->response.status == 200);
  CHECK(listener->response.body.empty());
  bool sawLength = false;
  for (const scriptnet::HttpHeader& header : listener->response.headers)
  {
    sawLength = sawLength || (lowered(header.name) == "content-length" &&
                              header.value == "100");
  }
  CHECK(sawLength);
}

TEST_CASE(
    "the platform provider answers a 304 for a resource over the size limit",
    "[scriptnet][platform]")
{
  // A 304 may name the Content-Length of the representation it stands for.
  LoopbackServer server({{"HTTP/1.1 304 Not Modified\r\n"
                          "Content-Length: 100\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());
  scriptnet::NetLimits limits = scriptnet::limits();
  limits.maxResponseBodyBytes = 8;
  scriptnet::setLimits(limits);

  scriptnet::HttpRequest request = get("/cached");
  request.headers = {{"If-None-Match", "\"v1\""}};
  auto listener = fetchAndWait(std::move(request));
  REQUIRE(listener->done);
  REQUIRE(listener->ok);
  CHECK(listener->response.status == 304);
  CHECK(listener->response.body.empty());
}

TEST_CASE(
    "the platform provider enforces the script's total timeout",
    "[scriptnet][platform]")
{
  CannedResponse slow;
  slow.text = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n"
              "Connection: close\r\n\r\n";
  slow.delayMs = 2000;
  LoopbackServer server({slow});
  LoopbackNetwork network(server.port());

  scriptnet::HttpRequest request = get("/slow");
  request.timeoutMs = 200;
  auto started = std::chrono::steady_clock::now();
  auto listener = fetchAndWait(std::move(request));
  auto elapsed = std::chrono::steady_clock::now() - started;

  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Timeout);
  CHECK(elapsed < std::chrono::milliseconds(1500));
}

TEST_CASE(
    "the platform provider settles a timeout shorter than its own setup",
    "[scriptnet][platform]")
{
  // The deadline can pass while the transport is still opening the
  // request; the answer is still a timeout, never a crash or a hang. The
  // server accepts no connection, so nothing could answer either way.
  LoopbackServer server({});
  LoopbackNetwork network(server.port());

  scriptnet::HttpRequest request = get("/never");
  request.timeoutMs = 1;
  auto listener = fetchAndWait(std::move(request));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Timeout);
}

TEST_CASE(
    "the platform provider delivers a 3xx without a Location as an answer",
    "[scriptnet][platform]")
{
  LoopbackServer server({{"HTTP/1.1 304 Not Modified\r\n"
                          "ETag: \"v2\"\r\n"
                          "Content-Length: 0\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());

  auto listener = fetchAndWait(get("/cached"));
  REQUIRE(listener->done);
  REQUIRE(listener->ok);
  CHECK(listener->response.status == 304);
}

#if defined(_WIN32) || defined(WITH_RIVE_SCRIPTNET_CURL)
// The transports that read header bytes and follow redirects themselves.

// WinHTTP decodes header bytes with the system's ANSI code page; the
// transport turns them back into the bytes the server sent.
TEST_CASE(
    "the platform provider hands header bytes through untouched",
    "[scriptnet][platform]")
{
  LoopbackServer server({{std::string("HTTP/1.1 200 OK\r\n"
                                      "X-Bytes: caf\xC3\xA9 \x80\r\n"
                                      "Content-Length: 0\r\n"
                                      "Connection: close\r\n\r\n")}});
  LoopbackNetwork network(server.port());

  auto listener = fetchAndWait(get("/bytes"));
  REQUIRE(listener->ok);
  std::string value;
  for (const scriptnet::HttpHeader& header : listener->response.headers)
  {
    if (lowered(header.name) == "x-bytes")
    {
      value = header.value;
    }
  }
  CHECK(value == std::string("caf\xC3\xA9 \x80"));
}

TEST_CASE(
    "the platform provider percent-encodes a raw UTF-8 Location before the "
    "policy sees it",
    "[scriptnet][platform]")
{
  // Refused for its host, not for the bytes: the encoding came first.
  LoopbackServer server(
      {{std::string("HTTP/1.1 302 Found\r\n"
                    "Location: https://editor.rive.app/caf\xC3\xA9 x\r\n"
                    "Content-Length: 0\r\n"
                    "Connection: close\r\n\r\n")}});
  LoopbackNetwork network(server.port());

  auto listener = fetchAndWait(get("/redirect"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Policy);
  CHECK(
      listener->error.message ==
      "a redirect was refused: Rive's own hosts are not reachable from "
      "scripts");
}
#endif

#if defined(__APPLE__) || defined(_WIN32) || defined(WITH_RIVE_SCRIPTNET_CURL)
// The transports that check addresses.

TEST_CASE(
    "the platform provider refuses a host that resolves to a local address "
    "before sending",
    "[scriptnet][platform]")
{
  LoopbackServer server({{"HTTP/1.1 200 OK\r\n"
                          "Content-Length: 0\r\n"
                          "Connection: close\r\n\r\n"}});
  LoopbackNetwork network(server.port());
  // As outside tests: the loopback server stands in for a public name
  // whose address turns out to be local.
  scriptnet::setLimits(scriptnet::NetLimits());

  auto listener = fetchAndWait(get("/intranet"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Policy);
  CHECK(listener->error.message == "the host resolves to a loopback address");
  // No request reached the server. (WinHTTP does connect before the close
  // takes effect, so a connection with nothing on it may be recorded as an
  // empty request after the server's receive timeout, well after this.)
  for (const std::string& request : server.requests())
  {
    CHECK(request.empty());
  }
}

namespace
{
// A 200 with `body`, on a connection kept open for the next when asked.
CannedResponse answer(const std::string& body, bool keepAlive = false)
{
  CannedResponse canned;
  canned.text = "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(body.size()) +
                (keepAlive ? "" : "\r\nConnection: close") + "\r\n\r\n" + body;
  canned.keepAlive = keepAlive;
  return canned;
}

void signAnything(
    const std::string&,
    scriptnet::CloudEndpoint::HelloSigned done)
{
  done(true, "{}", "SIG");
}

// The host's rive-cloud endpoint on loopback, with the address check on, for
// one test. The server answers its challenge, its hello and then the request.
struct LocalEngine
{
  LocalEngine()
  {
    // As outside tests, where the endpoint's is the one local address.
    scriptnet::setLimits(scriptnet::NetLimits());
    scriptnet::CloudEndpoint endpoint;
    endpoint.baseUrl = "http://127.0.0.1";
    endpoint.namespaceId = "ns_test";
    endpoint.signHello = signAnything;
    scriptnet::setCloudEndpoint(std::move(endpoint));
  }
  ~LocalEngine() { scriptnet::setCloudEndpoint(scriptnet::CloudEndpoint()); }

  static std::vector<CannedResponse> answers(bool keepAlive)
  {
    return {
        answer("{\"challenge\":\"v1.abc\",\"expires_in\":60}", keepAlive),
        answer("{\"token\":\"tok.A_1\",\"player_id\":\"p_one\"}", keepAlive),
        answer("{\"value\":1}", keepAlive)};
  }

  rcp<RecordingListener> fetch()
  {
    scriptnet::HttpRequest request;
    request.url = "rive-cloud:/v1/app/data/a";
    return fetchAndWait(std::move(request));
  }
};
} // namespace

TEST_CASE(
    "the platform provider lets the host's rive-cloud endpoint be local",
    "[scriptnet][platform]")
{
  LoopbackServer server(LocalEngine::answers(false));
  LoopbackNetwork network(server.port());
  LocalEngine engine;

  auto listener = engine.fetch();
  REQUIRE(listener->done);
  REQUIRE(listener->ok);
  CHECK(
      std::string(
          listener->response.body.begin(),
          listener->response.body.end()) == "{\"value\":1}");
  CHECK(server.requests().size() == 3);
}

TEST_CASE(
    "the platform provider checks a script's request on a connection the "
    "host's endpoint left open",
    "[scriptnet][platform]")
{
  // All kept alive, so a transport that pools connections could carry the
  // script's request over the endpoint's.
  std::vector<CannedResponse> answers = LocalEngine::answers(true);
  answers.push_back(answer("{}", true));
  LoopbackServer server(answers);
  LoopbackNetwork network(server.port());
  LocalEngine engine;
  REQUIRE(engine.fetch()->ok);

  auto listener = fetchAndWait(get("/intranet"));
  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Policy);
  CHECK(listener->error.message == "the host resolves to a loopback address");
  // A connection refused before any request on it may record an empty one.
  size_t sent = 0;
  for (const std::string& request : server.requests())
  {
    sent += request.empty() ? 0 : 1;
  }
  CHECK(sent == 3);
}
#endif

TEST_CASE(
    "the platform provider feeds a listener that reads the body as it arrives",
    "[scriptnet][platform]")
{
  LoopbackServer server({{"HTTP/1.1 200 OK\r\n"
                          "Content-Length: 5\r\n"
                          "Connection: close\r\n\r\nhello"}});
  LoopbackNetwork network(server.port());
  auto listener = make_rcp<StreamingListener>();
  scriptnet::RequestId id = scriptnet::fetch(
      LoopbackNetwork::kOwner,
      get("/stream"),
      listener);
  REQUIRE(pollUntil([&] { return listener->done; }));
  REQUIRE(listener->ok);
  CHECK(listener->response.status == 200);
  CHECK(listener->response.body.empty());
  std::string body;
  CHECK(readRest(id, body) == scriptnet::BodyState::End);
  CHECK(body == "hello");
}

TEST_CASE(
    "the platform provider times a body it hands over whole",
    "[scriptnet][platform]")
{
  // The headers and part of the body arrive; the rest never does.
  std::atomic<bool> sendRest{false};
  CannedResponse stalled;
  stalled.text = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
                 "Content-Type: application/octet-stream\r\n"
                 "Connection: close\r\n\r\nfirst";
  stalled.tail = "later";
  stalled.tailGate = &sendRest;
  LoopbackServer server({stalled});
  LoopbackNetwork network(server.port());

  scriptnet::HttpRequest request = get("/stalled");
  request.timeoutMs = 300;
  auto started = std::chrono::steady_clock::now();
  auto listener = fetchAndWait(std::move(request));
  auto elapsed = std::chrono::steady_clock::now() - started;
  sendRest = true;

  REQUIRE(listener->done);
  CHECK_FALSE(listener->ok);
  CHECK(listener->error.code == scriptnet::NetErrorCode::Timeout);
  // By the transport's own clock, not the watchdog that trails it by 5 s.
  CHECK(elapsed < std::chrono::milliseconds(4000));
}

namespace
{
// Reads `id`'s body until it has as much as `text`, ends or fails; what it
// read.
std::string readUntil(scriptnet::RequestId id, const std::string& text)
{
  std::string read;
  pollUntil([&] {
    std::vector<uint8_t> bytes;
    scriptnet::NetError error;
    scriptnet::BodyState state = scriptnet::readBody(id, &bytes, &error);
    read.append(bytes.begin(), bytes.end());
    return read.size() >= text.size() || state == scriptnet::BodyState::End ||
           state == scriptnet::BodyState::Failed;
  });
  return read;
}
} // namespace

TEST_CASE(
    "the platform provider gives a response ahead of a body still arriving",
    "[scriptnet][platform]")
{
  std::atomic<bool> sendRest{false};
  CannedResponse slow;
  slow.text = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
              "Content-Type: application/octet-stream\r\n"
              "Connection: close\r\n\r\nfirst";
  slow.tail = "later";
  slow.tailGate = &sendRest;
  LoopbackServer server({slow});
  LoopbackNetwork network(server.port());
  auto listener = make_rcp<StreamingListener>();
  scriptnet::RequestId id = scriptnet::fetch(
      LoopbackNetwork::kOwner,
      get("/slow"),
      listener);
  // Both arrive while the server still holds the rest back.
  REQUIRE(pollUntil([&] { return listener->done; }));
  REQUIRE(listener->ok);
  std::string body = readUntil(id, "first");
  CHECK(body == "first");
  sendRest = true;
  CHECK(readRest(id, body) == scriptnet::BodyState::End);
  CHECK(body == "firstlater");
}

TEST_CASE(
    "the platform provider's timeout does not cover a body read as it arrives",
    "[scriptnet][platform]")
{
  std::atomic<bool> sendRest{false};
  CannedResponse slow;
  slow.text = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
              "Content-Type: application/octet-stream\r\n"
              "Connection: close\r\n\r\nfirst";
  slow.tail = "later";
  slow.tailGate = &sendRest;
  LoopbackServer server({slow});
  LoopbackNetwork network(server.port());
  auto listener = make_rcp<StreamingListener>();
  scriptnet::HttpRequest request = get("/slow");
  request.timeoutMs = 2000;
  scriptnet::RequestId id = scriptnet::fetch(
      LoopbackNetwork::kOwner,
      std::move(request),
      listener);
  REQUIRE(pollUntil([&] { return listener->done; }));
  REQUIRE(listener->ok);
  std::string body = readUntil(id, "first");
  // The rest is sent well after the timeout, and still arrives.
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  sendRest = true;
  CHECK(readRest(id, body) == scriptnet::BodyState::End);
  CHECK(body == "firstlater");
}

TEST_CASE(
    "the platform provider stops reading a body nobody takes",
    "[scriptnet][platform]")
{
  // More than the session and the sockets hold between them, in a pattern
  // that shows bytes out of order.
  CannedResponse big;
  std::string body(64 << 20, '\0');
  for (size_t i = 0; i < body.size(); i++)
  {
    body[i] = (char)(i % 251);
  }
  big.text = "HTTP/1.1 200 OK\r\nContent-Length: " +
             std::to_string(body.size()) +
             "\r\nContent-Type: application/octet-stream"
             "\r\nConnection: close\r\n\r\n" +
             body;
  big.paceBytes = 256 << 10;
  LoopbackServer server({big});
  LoopbackNetwork network(server.port());
  // 64 bytes of budget across 8 requests: 8 unread bytes stop a body.
  scriptnet::NetLimits limits = scriptnet::limits();
  limits.maxUndeliveredBytesPerOwner = 64;
  scriptnet::setLimits(limits);
  auto listener = make_rcp<StreamingListener>();
  scriptnet::RequestId id = scriptnet::fetch(
      LoopbackNetwork::kOwner,
      get("/big"),
      listener);
  REQUIRE(pollUntil([&] { return listener->done; }));
  // Left alone, the server ends up unable to send: wait for it to stand
  // still for a while.
  size_t sent = 0;
  auto stoodSince = std::chrono::steady_clock::now();
  pollUntil([&] {
    auto now = std::chrono::steady_clock::now();
    if (server.sent() != sent)
    {
      sent = server.sent();
      stoodSince = now;
    }
    return now - stoodSince > std::chrono::milliseconds(500);
  });
  CHECK(sent < big.text.size());
  // Reading starts it again, through to the end, with room to move.
  limits.maxUndeliveredBytesPerOwner = scriptnet::NetLimits()
                                           .maxUndeliveredBytesPerOwner;
  scriptnet::setLimits(limits);
  std::string read;
  CHECK(readRest(id, read) == scriptnet::BodyState::End);
  // Parenthesized so a failure does not print both.
  CHECK((read == body));
}

TEST_CASE(
    "the platform provider drops the connection of a request it is told to "
    "abort",
    "[scriptnet][platform]")
{
  // The head and part of the body arrive, and the transport is left waiting
  // for the rest, which only its giving up ends.
  CannedResponse held;
  held.text = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n"
              "Content-Type: application/octet-stream\r\n"
              "Connection: close\r\n\r\nfirst";
  held.untilClosed = true;
  LoopbackServer server({held});
  LoopbackNetwork network(server.port());
  auto listener = make_rcp<StreamingListener>();
  scriptnet::RequestId id = scriptnet::fetch(
      LoopbackNetwork::kOwner,
      get("/held"),
      listener);
  REQUIRE(pollUntil([&] { return listener->done; }));
  REQUIRE(listener->ok);
  CHECK(readUntil(id, "first") == "first");
  scriptnet::cancel(id);
  CHECK(pollUntil([&] { return server.closedByClient(); }));
}

#endif // WITH_RIVE_SCRIPTNET && (__APPLE__ || _WIN32 || curl || ART host)
