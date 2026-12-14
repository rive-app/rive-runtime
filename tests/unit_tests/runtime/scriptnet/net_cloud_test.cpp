#ifdef WITH_RIVE_SCRIPTNET

#include "catch.hpp"
#include "rive/scriptnet/net.hpp"

#include <chrono>
#include <functional>
#include <thread>
#include <tuple>
#include <string>
#include <utility>
#include <vector>

using namespace rive;
using namespace rive::scriptnet;

namespace
{
const uint64_t kOwner = 77;
const char* kBase = "http://127.0.0.1:8700/v1/ns/ns_test";
// What a sign-in with Rive brings back to the page.
const char* kRiveCredential =
    "{\"provider\":\"rive\",\"code\":\"c1\",\"code_verifier\":\"v1\","
    "\"redirect_uri\":\"https://game.rive.to/\"}";
// What the host adds to every hello, signed by the test's device key.
const char* kDevice = "\"device\":{\"key\":{\"kty\":\"EC\"},\"sig\":\"SIG\"},"
                      "\"install_id\":\"install-1\"";

// Each test runs four ways: for a listener that takes its body whole and one
// that reads it as it arrives, from a transport that reports a response
// whole and one that reports it in steps. Host sets these.
bool g_listenerStreams = false;
bool g_transportSteps = false;

class Transport : public Provider
{
public:
  struct Start
  {
    RequestId id;
    HttpRequest request;
  };
  std::vector<Start> starts;
  // Runs once, inside the next start().
  std::function<void()> duringStart;
  void start(RequestId id, const HttpRequest& request) override
  {
    starts.push_back({id, request});
    if (auto hook = std::exchange(duringStart, nullptr))
    {
      hook();
    }
  }
};

class Result : public FetchListener
{
public:
  RequestId id = 0;
  bool settled = false;
  uint16_t status = 0;
  std::string body;
  std::string url;
  std::string error;
  bool streams() const override { return g_listenerStreams; }
  void onResponse(HttpResponse&& response) override
  {
    settled = true;
    status = response.status;
    url = response.url;
    if (!g_listenerStreams)
    {
      body.assign(response.body.begin(), response.body.end());
      return;
    }
    // The host read the answer whole, so all of it is there to read, and
    // none of it came with the response.
    CHECK(response.body.empty());
    std::vector<uint8_t> bytes;
    NetError failure;
    while (readBody(id, &bytes, &failure) == BodyState::Data)
    {
      body.append(bytes.begin(), bytes.end());
    }
    CHECK(failure.message.empty());
  }
  void onError(const NetError& failure) override
  {
    settled = true;
    error = std::string(netErrorCodeName(failure.code)) + ": " +
            failure.message;
  }
};

std::string header(const HttpRequest& request, const char* name)
{
  for (const HttpHeader& each : request.headers)
  {
    if (lowerAscii(each.name) == name)
    {
      return each.value;
    }
  }
  return "";
}

std::string text(const HttpRequest& request)
{
  return std::string(request.body.begin(), request.body.end());
}

bool refusedBy(const rcp<Result>& result, const char* code)
{
  return result->settled && result->error.rfind(code, 0) == 0;
}

// A host with an endpoint, a device key that signs anything as "SIG", and a
// transport the test answers by hand. The test plays rive/cloud: it asks for
// a challenge and says hello, as the module does.
struct Host
{
  rcp<Transport> transport = make_rcp<Transport>();
  std::vector<std::string> signedMessages;
  // Answered so far, so a test reads the starts in order.
  size_t next = 0;
  // Signing in: the sign-ins scripts started and the last one's completion,
  // and how often the device key was forgotten.
  std::vector<std::string> signIns;
  CloudEndpoint::SignInDone signInDone;
  int forgets = 0;

  Host()
  {
    g_listenerStreams = GENERATE(false, true);
    g_transportSteps = GENERATE(false, true);
    setProvider(transport);
    setLimits(NetLimits());
    setGeneralFetchEnabled(false);
    cameBack("");
  }

  // Names the host's endpoint again, as a page that loads with `credential`,
  // what a sign-in brought back, or none.
  void cameBack(const std::string& credential)
  {
    CloudEndpoint endpoint;
    endpoint.baseUrl = "http://127.0.0.1:8700/";
    endpoint.namespaceId = "ns_test";
    endpoint.installId = "install-1";
    endpoint.signHello =
        [this](const std::string& message, CloudEndpoint::HelloSigned done) {
          signedMessages.push_back(message);
          done(true, "{\"kty\":\"EC\"}", "SIG");
        };
    endpoint.startSignIn =
        [this](const std::string& provider, CloudEndpoint::SignInDone done) {
          signIns.push_back(provider);
          signInDone = std::move(done);
        };
    endpoint.credential = credential;
    endpoint.forgetDevice = [this]() { forgets++; };
    setCloudEndpoint(std::move(endpoint));
    next = transport->starts.size();
  }
  ~Host()
  {
    for (uint64_t owner = kOwner; owner < kOwner + 4; owner++)
    {
      cancelAllForOwner(owner);
    }
    setCloudEndpoint(CloudEndpoint());
    setGeneralFetchEnabled(true);
    setProvider(nullptr);
  }

  // A script's request: from `owner`, a VM, for the file's endpoint `cloud`
  // or the host's.
  rcp<Result> sendFrom(
      uint64_t owner,
      CloudEndpointId cloud,
      const char* method,
      const char* path,
      const std::string& body = "",
      HttpHeaders headers = {})
  {
    auto result = make_rcp<Result>();
    HttpRequest request;
    request.method = method;
    request.url = std::string("rive-cloud:") + path;
    request.headers = std::move(headers);
    request.body.assign(body.begin(), body.end());
    result->id = fetch(owner, std::move(request), result, cloud);
    return result;
  }

  rcp<Result> send(
      const char* method,
      const char* path,
      const std::string& body = "",
      HttpHeaders headers = {})
  {
    return sendFrom(kOwner, 0, method, path, body, std::move(headers));
  }

  // The start sent to exactly `url`, which must exist.
  size_t indexOf(const std::string& url)
  {
    for (size_t i = 0; i < transport->starts.size(); i++)
    {
      if (transport->starts[i].request.url == url)
      {
        return i;
      }
    }
    FAIL("nothing was sent to " << url);
    return 0;
  }

  // The next request the transport was handed, which must exist.
  const HttpRequest& sent()
  {
    REQUIRE(transport->starts.size() > next);
    return transport->starts[next].request;
  }

  void answer(uint16_t status, const std::string& body)
  {
    answerAt(next++, status, body);
  }

  // Answers one out of turn, as a slow request's answer arrives.
  void answerAt(size_t index, uint16_t status, const std::string& body)
  {
    REQUIRE(transport->starts.size() > index);
    HttpResponse response;
    response.status = status;
    // As a transport reports it: the address the request went to.
    response.url = transport->starts[index].request.url;
    RequestId id = transport->starts[index].id;
    if (g_transportSteps)
    {
      respond(id, std::move(response));
      receive(id, (const uint8_t*)body.data(), body.size());
      finish(id);
    }
    else
    {
      response.body.assign(body.begin(), body.end());
      complete(id, std::move(response));
    }
    poll();
  }

  // Fails the next start, as a transport that could not connect.
  void failNext(const char* why = "connection refused")
  {
    REQUIRE(transport->starts.size() > next);
    fail(transport->starts[next++].id, NetError{NetErrorCode::Network, why});
    poll();
  }

  // Names another endpoint, whose device key signs as this one's does.
  void moveTo(const char* baseUrl, const char* namespaceId)
  {
    CloudEndpoint endpoint;
    endpoint.baseUrl = baseUrl;
    endpoint.namespaceId = namespaceId;
    endpoint.signHello =
        [this](const std::string& message, CloudEndpoint::HelloSigned done) {
          signedMessages.push_back(message);
          done(true, "{}", "S");
        };
    setCloudEndpoint(std::move(endpoint));
  }

  // Names an endpoint at `baseUrl` that starts at `homeUrl`, a home kept from
  // an earlier run, and keeps each home a hello names in `homes`.
  std::vector<std::string> homes;
  void cloudAt(const char* baseUrl, const char* homeUrl = "")
  {
    CloudEndpoint endpoint;
    endpoint.baseUrl = baseUrl;
    endpoint.namespaceId = "ns_test";
    endpoint.homeUrl = homeUrl;
    endpoint.signHello =
        [this](const std::string& message, CloudEndpoint::HelloSigned done) {
          signedMessages.push_back(message);
          done(true, "{}", "S");
        };
    endpoint.homeChanged = [this](const std::string& url) {
      homes.push_back(url);
    };
    setCloudEndpoint(std::move(endpoint));
    next = transport->starts.size();
  }

  // Fails every call the transport still holds, so none is still pending in
  // the next test. Calls already answered ignore it.
  void failUnanswered()
  {
    for (const Transport::Start& start : transport->starts)
    {
      fail(start.id, NetError{NetErrorCode::Network, "the test is over"});
    }
    poll();
  }

  // A script's hello with `members` after its challenge, such as
  // ,"display_name":"Ada". The host takes it in turn at the next poll.
  rcp<Result> hello(
      const std::string& members = "",
      const char* challenge = "v1.abc",
      uint64_t owner = kOwner)
  {
    auto result = sendFrom(
        owner,
        0,
        "POST",
        "/v1/hello",
        std::string("{\"challenge\":\"") + challenge + "\"" + members + "}");
    poll();
    return result;
  }

  // Says hello as rive/cloud does: asks for a challenge, says hello with
  // `members` and answers it with `answerBody`. Gives what the script got,
  // and keeps the body the engine saw in `helloSent`.
  std::string helloSent;
  rcp<Result> sayHelloWith(
      const std::string& answerBody,
      const std::string& members = "",
      const char* challenge = "v1.abc")
  {
    auto asked = send("POST", "/v1/hello/challenge");
    CHECK(sent().url == std::string(kBase) + "/hello/challenge");
    answer(200, std::string("{\"challenge\":\"") + challenge + "\"}");
    CHECK(asked->status == 200);
    auto said = hello(members, challenge);
    CHECK(sent().url == std::string(kBase) + "/hello");
    helloSent = text(sent());
    answer(200, answerBody);
    return said;
  }

  rcp<Result> sayHello(const char* token = "tok.A_1")
  {
    return sayHelloWith(
        std::string("{\"token\":\"") + token +
        "\",\"player_id\":\"p_one\",\"display_name\":\"Ada\"}");
  }

  // GET /v1/hello: the host answers it in one poll and delivers it in the
  // next.
  std::string session()
  {
    auto held = send("GET", "/v1/hello");
    poll();
    poll();
    CHECK(held->status == 200);
    return held->body;
  }

  // A script's sign-in with Rive, which the platform starts.
  rcp<Result> signIn()
  {
    auto started = send(
        "POST",
        "/v1/identity/sign-in",
        "{\"provider\":\"rive\"}");
    poll();
    return started;
  }

  // The platform's part of a sign-in is over.
  void platformAnswers(bool ok, const std::string& body)
  {
    REQUIRE(signInDone);
    std::exchange(signInDone, nullptr)(ok, body);
    poll();
  }

  // A page back from a sign-in that left a conflict: this device and the
  // account both have progress, and the host keeps the ticket lt.ONE_1.
  void conflicted()
  {
    cameBack(kRiveCredential);
    auto said = sayHelloWith(
        "{\"token\":\"tok.A\",\"player_id\":\"p_dev\",\"tier\":\"anonymous\","
        "\"identity\":{\"provider\":\"rive\",\"result\":\"link_conflict\","
        "\"account_player\":\"p_acc\",\"account_name\":\"Ada\","
        "\"link_ticket\":\"lt.ONE_1\"}}");
    CHECK(said->status == 200);
    CHECK(said->body.find("lt.ONE_1") == std::string::npos);
  }
};
} // namespace

TEST_CASE(
    "a rive-cloud request goes to the endpoint at once, as the host's own",
    "[scriptnet][cloud]")
{
  Host host;
  auto result = host.send("GET", "/v1/players/me/data/save");
  // No hello first: rive/cloud says hello, and the engine answers 401 to a
  // request with no token.
  REQUIRE(host.transport->starts.size() == 1);
  CHECK(host.sent().url == std::string(kBase) + "/players/me/data/save");
  CHECK(header(host.sent(), "authorization").empty());
  CHECK(host.sent().hostChosen);
  host.answer(401, "{\"error\":\"unauthorized\",\"challenge\":\"v1.x\"}");
  CHECK(result->status == 401);
  // The response names the rive-cloud URL, never the engine's address.
  CHECK(result->url == "rive-cloud:/v1/players/me/data/save");
  CHECK(host.signedMessages.empty());
}

TEST_CASE(
    "the host signs a script's hello, keeps its token and adds it to each "
    "request",
    "[scriptnet][cloud]")
{
  Host host;
  auto asked = host.send("POST", "/v1/hello/challenge");
  CHECK(host.sent().method == "POST");
  host.answer(200, "{\"challenge\":\"v1.abc\",\"expires_in\":60}");
  CHECK(asked->body == "{\"challenge\":\"v1.abc\",\"expires_in\":60}");

  auto said = host.hello(",\"display_name\":\"Ada\"");
  CHECK(
      host.signedMessages == std::vector<std::string>{"rive-hello-v1\nv1.abc"});
  CHECK(
      text(host.sent()) == std::string("{\"challenge\":\"v1.abc\","
                                       "\"display_name\":\"Ada\",") +
                               kDevice + "}");
  CHECK(host.sent().hostChosen);
  host.answer(
      200,
      "{\"token\":\"tok.A_1\",\"player_id\":\"p_one\",\"display_name\":"
      "\"Ada\"}");
  // The script hears who the player is, never the token.
  CHECK(said->status == 200);
  CHECK(said->body == "{\"player_id\":\"p_one\",\"display_name\":\"Ada\"}");
  CHECK(said->url == "rive-cloud:/v1/hello");

  auto data = host.send("GET", "/v1/app/data/x");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A_1");
  host.answer(200, "{\"value\":1}");
  CHECK(data->body == "{\"value\":1}");

  // Every script reads the last hello's answer from the host.
  CHECK(
      host.session() ==
      "{\"hello\":{\"player_id\":\"p_one\",\"display_name\":"
      "\"Ada\"},\"identity\":null,\"sign_in_pending\":false}");

  // The next hello names the player by its last token, as a challenge too.
  auto again = host.send("POST", "/v1/hello/challenge");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A_1");
  host.answer(200, "{\"challenge\":\"v1.def\"}");
  host.hello("", "v1.def");
  CHECK(
      text(host.sent()) == std::string("{\"challenge\":\"v1.def\",") + kDevice +
                               ",\"known_token\":\"tok.A_1\"}");
  host.answer(200, "{\"token\":\"tok.B\",\"player_id\":\"p_one\"}");
  host.send("GET", "/v1/app/data/x");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.B");
  host.failUnanswered();
}

TEST_CASE("a session with no token has no hello to give", "[scriptnet][cloud]")
{
  Host host;
  CHECK(
      host.session() ==
      "{\"hello\":null,\"identity\":null,\"sign_in_pending\":false}");
  // The host answered it: nothing went out.
  CHECK(host.transport->starts.empty());
}

TEST_CASE(
    "a script's hello names a plain challenge and none of what the host adds",
    "[scriptnet][cloud]")
{
  Host host;
  for (const char* body : {
           "",
           "[]",
           "{}",
           "{\"challenge\":1}",
           "{\"challenge\":\"\"}",
           "{\"challenge\":\"a\",\"challenge\":\"b\"}",
           "{\"challenge\":\"a\",\"display_name\":\"A\","
           "\"display_name\":\"B\"}",
           "{\"challenge\":\"a\",\"device\":{}}",
           "{\"challenge\":\"a\",\"install_id\":\"i\"}",
           "{\"challenge\":\"a\",\"known_token\":\"tok.X\"}",
           "{\"challenge\":\"a\",\"credential\":{\"provider\":\"rive\"}}",
           "{\"challenge\":\"a\",\"\\u0063redential\":{\"provider\":"
           "\"rive\"}}",
           "{\"challenge\":\"a\",\"display\\u005fname\":\"A\"}",
           "{\"challenge\":\"a\",\"resolve\":\"yes\"}",
       })
  {
    CAPTURE(body);
    auto refused = host.send("POST", "/v1/hello", body);
    poll();
    CHECK(refusedBy(refused, "policy:"));
  }
  CHECK(host.transport->starts.empty());
  CHECK(host.signedMessages.empty());

  // resolve is the host's to read: the engine never sees it.
  auto plain = host.hello(",\"resolve\":false");
  CHECK(
      text(host.sent()) ==
      std::string("{\"challenge\":\"v1.abc\",") + kDevice + "}");
  host.answer(200, "{\"token\":\"tok.A\"}");
  CHECK(plain->status == 200);
}

TEST_CASE(
    "a script cannot reach the hello routes another way or set the token",
    "[scriptnet][cloud]")
{
  Host host;
  for (auto [method, path] : std::vector<std::pair<const char*, const char*>>{
           {"PUT", "/v1/hello"},
           {"DELETE", "/v1/hello"},
           {"GET", "/v1/hello/challenge"},
           {"POST", "/v1/hello/other"},
           // The engine would decode these to the hello routes.
           {"POST", "/v1/%68ello/challenge"},
           {"POST", "/v1/hell%6f"},
           {"POST", "/v1/hello#probe"},
           {"POST", "/v1/./hello/challenge"},
       })
  {
    CAPTURE(method, path);
    auto refused = host.send(method, path, "{\"challenge\":\"a\"}");
    poll();
    CHECK(refusedBy(refused, "policy:"));
  }
  CHECK(host.transport->starts.empty());

  host.sayHello();
  auto write = host.send(
      "PUT",
      "/v1/players/me/data/save",
      "{}",
      {{"Authorization", "Bearer mine"},
       {"Idempotency-Key", "k.7"},
       {"X-Rive-Namespace", "ns_other"},
       {"Content-Type", "text/plain"}});
  const HttpRequest& sent = host.sent();
  CHECK(header(sent, "authorization") == "Bearer tok.A_1");
  CHECK(header(sent, "x-rive-namespace").empty());
  // The engine would read a text/plain body as a browser's wrapped request.
  CHECK(header(sent, "content-type") == "application/json");
  // rive/cloud makes its keys unique per run.
  CHECK(header(sent, "idempotency-key") == "k.7");
  host.answer(200, "{}");
  CHECK(write->status == 200);
}

TEST_CASE(
    "one hello at a time: another waits, then names the first's token",
    "[scriptnet][cloud]")
{
  Host host;
  // Two VMs, each with its own challenge.
  auto first = host.hello("", "v1.one", kOwner);
  auto second = host.hello("", "v1.two", kOwner + 1);
  auto data = host.sendFrom(kOwner + 1, 0, "GET", "/v1/app/data/a");
  poll();
  // Only the first went: the second, and what its VM sent after it, wait.
  REQUIRE(host.transport->starts.size() == 1);
  CHECK(host.signedMessages.size() == 1);
  host.answer(200, "{\"token\":\"tok.ONE\",\"player_id\":\"p_one\"}");
  CHECK(first->status == 200);
  REQUIRE(host.transport->starts.size() == 3);
  CHECK(host.signedMessages.back() == "rive-hello-v1\nv1.two");
  CHECK(
      text(host.sent()).find("\"known_token\":\"tok.ONE\"") !=
      std::string::npos);
  host.answer(200, "{\"token\":\"tok.TWO\",\"player_id\":\"p_one\"}");
  CHECK(second->status == 200);
  // What waited behind it went with the token there was.
  CHECK(header(host.sent(), "authorization") == "Bearer tok.ONE");
  host.answer(200, "{}");
  CHECK(data->status == 200);

  // A hello that never reached the engine lets the next one go.
  auto lost = host.hello("", "v1.three", kOwner);
  auto after = host.hello("", "v1.four", kOwner + 1);
  host.failNext();
  CHECK(lost->error == "network: connection refused");
  poll();
  CHECK(host.signedMessages.back() == "rive-hello-v1\nv1.four");
  host.answer(200, "{\"token\":\"tok.FOUR\"}");
  CHECK(after->status == 200);
}

TEST_CASE(
    "a 401 with a challenge drops the token it was sent with, and no other",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  // A route that refuses this player says so without a challenge: the token
  // stays.
  auto refused = host.send("GET", "/v1/app/data/a");
  host.answer(401, "{\"error\":\"forbidden\"}");
  CHECK(refused->status == 401);
  host.send("GET", "/v1/app/data/b");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A");
  size_t slow = host.next++;

  // A new token arrives before the old one's 401: the new one stays.
  host.sayHello("tok.B");
  host.answerAt(slow, 401, "{\"error\":\"unauthorized\",\"challenge\":\"v\"}");
  host.send("GET", "/v1/app/data/c");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.B");
  host.answer(200, "{}");

  // Its own 401 drops it, so the script says hello again.
  auto expired = host.send("GET", "/v1/app/data/d");
  host.answer(401, "{\"error\":\"unauthorized\",\"challenge\":\"v1.x\"}");
  CHECK(expired->status == 401);
  CHECK(host.session().rfind("{\"hello\":null,", 0) == 0);
  host.send("GET", "/v1/app/data/e");
  CHECK(header(host.sent(), "authorization").empty());
  // The token is gone, but the engine still knows the player by it.
  host.next = host.transport->starts.size();
  host.sayHelloWith("{\"token\":\"tok.C\"}");
  CHECK(host.helloSent.find("\"known_token\":\"tok.B\"") != std::string::npos);
  host.failUnanswered();
}

TEST_CASE(
    "a refused or unreadable hello keeps no token, and the script hears why",
    "[scriptnet][cloud]")
{
  Host host;
  auto named = host.hello(",\"display_name\":\"Bad\"");
  host.answer(
      400,
      "{\"error\":\"bad_request\",\"message\":\"display_name is not "
      "allowed\"}");
  CHECK(named->status == 400);
  CHECK(named->body.find("display_name is not allowed") != std::string::npos);

  // Something in front of the engine refused it.
  auto proxied = host.hello();
  host.answer(502, "Bad Gateway");
  CHECK(proxied->status == 502);
  CHECK(proxied->body == "Bad Gateway");

  // A 200 with no token the host can read is no player.
  auto unreadable = host.hello();
  host.answer(200, "not json {\"token\":\"tok.X\"}");
  CHECK(unreadable->status == 502);
  CHECK(unreadable->body.find("bad_response") != std::string::npos);
  auto tokenless = host.hello();
  host.answer(200, "{\"player_id\":\"p_one\"}");
  CHECK(tokenless->status == 502);

  CHECK(host.session().rfind("{\"hello\":null,", 0) == 0);
  host.send("GET", "/v1/app/data/a");
  CHECK(header(host.sent(), "authorization").empty());
  host.failUnanswered();
}

TEST_CASE(
    "requests made for one endpoint never carry the next one's token",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  auto out = host.send("GET", "/v1/app/data/a");
  size_t slow = host.next++;
  // A hello waiting for its turn behind another, when the host names
  // another endpoint.
  auto saying = host.hello("", "v1.one", kOwner + 1);
  auto waiting = host.hello("", "v1.two", kOwner + 2);
  size_t stale = host.next++;
  host.moveTo("http://127.0.0.1:9900", "ns_other");
  poll();
  CHECK(refusedBy(waiting, "aborted:"));

  // The hello already out is answered, but its token is not the new
  // endpoint's.
  host.answerAt(stale, 200, "{\"token\":\"tok.OLD\",\"player_id\":\"p\"}");
  CHECK(saying->status == 200);
  CHECK(saying->body == "{\"player_id\":\"p\"}");
  const char* other = "http://127.0.0.1:9900/v1/ns/ns_other";
  auto fresh = host.send("GET", "/v1/app/data/c");
  CHECK(host.sent().url == std::string(other) + "/app/data/c");
  CHECK(header(host.sent(), "authorization").empty());
  host.answer(401, "{}");

  auto said = host.hello("", "v1.new");
  CHECK(host.sent().url == std::string(other) + "/hello");
  // A new endpoint is a new player: no known_token.
  CHECK(text(host.sent()).find("known_token") == std::string::npos);
  host.answer(200, "{\"token\":\"tok.C\",\"player_id\":\"p_two\"}");
  CHECK(said->status == 200);

  // The first endpoint's 401 to the request it had is the script's to see,
  // and the new endpoint's token stays.
  host.answerAt(slow, 401, "{\"error\":\"unauthorized\",\"challenge\":\"v\"}");
  CHECK(out->status == 401);
  host.send("GET", "/v1/app/data/d");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.C");
  host.failUnanswered();
}

TEST_CASE(
    "a request readied for one endpoint is not sent once there is another",
    "[scriptnet][cloud]")
{
  Host host;
  host.hello("", "v1.one", kOwner);
  // Another VM's hello waits for the first, and its requests behind it.
  auto said = host.hello("", "v1.two", kOwner + 1);
  auto first = host.sendFrom(kOwner + 1, 0, "PUT", "/v1/app/data/a", "{}");
  auto second = host.sendFrom(kOwner + 1, 0, "PUT", "/v1/app/data/b", "{}");
  REQUIRE(host.transport->starts.size() == 1);
  // The first hello's answer readies all three, and the host names another
  // endpoint while the transport is handed the hello.
  host.transport->duringStart = [&host] {
    host.moveTo("http://127.0.0.1:9900", "ns_other");
  };
  host.answer(200, "{\"token\":\"tok.A\"}");
  poll();
  CHECK(host.transport->starts.size() == 2);
  CHECK(refusedBy(first, "aborted:"));
  CHECK(refusedBy(second, "aborted:"));
  // The hello already handed over is answered as any other.
  host.answer(200, "{\"token\":\"tok.B\"}");
  CHECK(said->status == 200);
}

TEST_CASE(
    "a key may hold dots, and no segment is a dot segment",
    "[scriptnet][cloud]")
{
  Host host;
  auto parent = host.send("GET", "/v1/players/../x");
  auto encoded = host.send("GET", "/v1/players/%2E%2e/x");
  auto mixed = host.send("GET", "/v1/players/me/data/.%2e");
  auto last = host.send("GET", "/v1/players/me/data/.");
  poll();
  CHECK(refusedBy(parent, "policy:"));
  CHECK(refusedBy(encoded, "policy:"));
  CHECK(refusedBy(mixed, "policy:"));
  CHECK(refusedBy(last, "policy:"));
  CHECK(host.transport->starts.empty());

  auto dotted = host.send("GET", "/v1/players/me/data/save..bak");
  CHECK(host.sent().url == std::string(kBase) + "/players/me/data/save..bak");
  host.answer(200, "{}");
  auto hidden = host.send("GET", "/v1/players/me/data/...");
  CHECK(host.sent().url == std::string(kBase) + "/players/me/data/...");
  host.answer(200, "{}");
  auto listed = host.send("GET", "/v1/players/me/data?prefix=v1..&after=..");
  CHECK(
      host.sent().url ==
      std::string(kBase) + "/players/me/data?prefix=v1..&after=..");
  host.answer(200, "{}");
  CHECK(dotted->status == 200);
  CHECK(hidden->status == 200);
  CHECK(listed->status == 200);
}

TEST_CASE(
    "a host with no device key refuses a hello, and sends the rest",
    "[scriptnet][cloud]")
{
  Host host;
  CloudEndpoint endpoint;
  endpoint.baseUrl = "http://127.0.0.1:8700";
  endpoint.namespaceId = "ns_test";
  setCloudEndpoint(std::move(endpoint));
  auto said = host.hello();
  poll();
  CHECK(refusedBy(said, "policy: this host has no device key"));
  auto data = host.send("GET", "/v1/app/data/a");
  host.answer(200, "{}");
  CHECK(data->status == 200);
}

TEST_CASE(
    "a signature that comes later sends the hello, unless the endpoint changed",
    "[scriptnet][cloud]")
{
  Host host;
  std::vector<CloudEndpoint::HelloSigned> pending;
  CloudEndpoint endpoint;
  endpoint.baseUrl = "http://127.0.0.1:8700";
  endpoint.namespaceId = "ns_test";
  endpoint.signHello =
      [&pending](const std::string&, CloudEndpoint::HelloSigned done) {
        pending.push_back(std::move(done));
      };
  setCloudEndpoint(endpoint);
  auto said = host.hello();
  poll();
  // Waiting on the key: nothing is sent, however often it polls, and no other
  // hello starts.
  REQUIRE(pending.size() == 1);
  auto other = host.hello("", "v1.other", kOwner + 1);
  poll();
  CHECK(pending.size() == 1);
  CHECK(host.transport->starts.empty());
  pending[0](true, "{}", "S");
  REQUIRE(host.transport->starts.size() == 1);
  CHECK(host.sent().url == std::string(kBase) + "/hello");
  host.answer(200, "{\"token\":\"tok.A\"}");
  CHECK(said->status == 200);
  poll();
  REQUIRE(pending.size() == 2);

  // A signature for an endpoint since replaced is dropped.
  setCloudEndpoint(endpoint);
  pending[1](true, "{}", "S");
  poll();
  CHECK(refusedBy(other, "aborted:"));
  CHECK(host.transport->starts.size() == 1);
}

TEST_CASE(
    "a device key that never signs fails the hello after the timeout",
    "[scriptnet][cloud]")
{
  Host host;
  NetLimits quick;
  quick.defaultTimeoutMs = 1;
  setLimits(quick);
  CloudEndpoint::HelloSigned kept;
  CloudEndpoint endpoint;
  endpoint.baseUrl = "http://127.0.0.1:8700";
  endpoint.namespaceId = "ns_test";
  endpoint.signHello =
      [&kept](const std::string&, CloudEndpoint::HelloSigned done) {
        kept = std::move(done);
      };
  setCloudEndpoint(std::move(endpoint));
  auto said = host.hello();
  REQUIRE(kept);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  poll();
  poll();
  CHECK(refusedBy(said, "timeout: the device key did not sign"));
  // Its signature, when it comes at last, sends nothing.
  kept(true, "{}", "S");
  CHECK(host.transport->starts.empty());
  // And the next hello may go.
  setLimits(NetLimits());
  host.hello("", "v1.def");
  CHECK(kept);
}

TEST_CASE(
    "a device key that cannot sign fails the hello, and the next one goes",
    "[scriptnet][cloud]")
{
  Host host;
  int signs = 0;
  CloudEndpoint endpoint;
  endpoint.baseUrl = "http://127.0.0.1:8700";
  endpoint.namespaceId = "ns_test";
  endpoint.signHello =
      [&signs](const std::string&, CloudEndpoint::HelloSigned done) {
        done(++signs > 1, "{}", "S");
      };
  setCloudEndpoint(std::move(endpoint));
  auto first = host.hello();
  poll();
  CHECK(first->error == "policy: the device key could not sign the hello");
  auto second = host.hello();
  host.answer(200, "{\"token\":\"tok.A\"}");
  CHECK(second->status == 200);
  CHECK(signs == 2);
}

TEST_CASE(
    "an endpoint that would change a request's path is refused",
    "[scriptnet][cloud]")
{
  Host host;
  for (auto [baseUrl, namespaceId] :
       std::vector<std::pair<const char*, const char*>>{
           {"ftp://cloud.example.com", "ns_test"},
           {"https://cloud.example.com?x=1", "ns_test"},
           {"https://user@cloud.example.com", "ns_test"},
           {"https://", "ns_test"},
           {"https://cloud.example.com", "ns/../other"},
           {"https://cloud.example.com", ""}})
  {
    CloudEndpoint endpoint;
    endpoint.baseUrl = baseUrl;
    endpoint.namespaceId = namespaceId;
    std::string error;
    CHECK_FALSE(setCloudEndpoint(endpoint, &error));
    CHECK_FALSE(error.empty());
  }
  // Refused means off, not left on the endpoint before it.
  auto result = host.send("GET", "/v1/app/data/a");
  poll();
  CHECK(refusedBy(result, "disabled:"));

  CloudEndpoint fine;
  fine.baseUrl = "https://cloud.example.com/";
  fine.namespaceId = "ns_Test-1";
  CHECK(setCloudEndpoint(fine));
}

TEST_CASE(
    "files on two endpoints keep their own sessions and tokens",
    "[scriptnet][cloud]")
{
  Host host;
  const std::string kTwo = "http://127.0.0.1:8701/v1/ns/ns_two";
  CloudEndpoint other;
  other.baseUrl = "http://127.0.0.1:8701";
  other.namespaceId = "ns_two";
  other.signHello = [](const std::string&, CloudEndpoint::HelloSigned done) {
    done(true, "{}", "S2");
  };
  CloudEndpointId two = addCloudEndpoint(std::move(other));
  REQUIRE(two != 0);

  // A hello for each goes at once: each endpoint has its own turn.
  auto mine = host.hello("", "v1.one");
  auto theirs = host.sendFrom(
      kOwner + 1,
      two,
      "POST",
      "/v1/hello",
      "{\"challenge\":\"v1.two\"}");
  poll();
  size_t helloTwo = host.indexOf(kTwo + "/hello");
  CHECK(
      text(host.transport->starts[helloTwo].request).find("\"sig\":\"S2\"") !=
      std::string::npos);
  host.answerAt(
      host.indexOf(std::string(kBase) + "/hello"),
      200,
      "{\"token\":\"tok.ONE\"}");
  host.answerAt(helloTwo, 200, "{\"token\":\"tok.TWO\"}");
  CHECK(mine->status == 200);
  CHECK(theirs->status == 200);

  host.send("GET", "/v1/app/data/a");
  host.sendFrom(kOwner + 1, two, "GET", "/v1/app/data/b");
  size_t a = host.indexOf(std::string(kBase) + "/app/data/a");
  size_t b = host.indexOf(kTwo + "/app/data/b");
  CHECK(
      header(host.transport->starts[a].request, "authorization") ==
      "Bearer tok.ONE");
  CHECK(
      header(host.transport->starts[b].request, "authorization") ==
      "Bearer tok.TWO");

  // Releasing the file's endpoint leaves the host's session alone, and the
  // file's later requests reach no endpoint at all.
  removeCloudEndpoint(two);
  auto gone = host.sendFrom(kOwner + 1, two, "GET", "/v1/app/data/c");
  poll();
  CHECK(refusedBy(gone, "disabled:"));
  host.send("GET", "/v1/app/data/d");
  size_t d = host.indexOf(std::string(kBase) + "/app/data/d");
  CHECK(
      header(host.transport->starts[d].request, "authorization") ==
      "Bearer tok.ONE");
  host.failUnanswered();
}

TEST_CASE(
    "releasing an endpoint fails the hello waiting for its turn",
    "[scriptnet][cloud]")
{
  Host host;
  std::vector<CloudEndpoint::HelloSigned> pending;
  CloudEndpoint other;
  other.baseUrl = "http://127.0.0.1:8701";
  other.namespaceId = "ns_two";
  other.signHello =
      [&pending](const std::string&, CloudEndpoint::HelloSigned done) {
        pending.push_back(std::move(done));
      };
  CloudEndpointId two = addCloudEndpoint(std::move(other));
  auto signing = host.sendFrom(
      kOwner + 1,
      two,
      "POST",
      "/v1/hello",
      "{\"challenge\":\"v1.a\"}");
  auto waiting = host.sendFrom(
      kOwner + 2,
      two,
      "POST",
      "/v1/hello",
      "{\"challenge\":\"v1.b\"}");
  poll();
  REQUIRE(pending.size() == 1);
  removeCloudEndpoint(two);
  poll();
  CHECK(refusedBy(signing, "aborted: the file"));
  CHECK(refusedBy(waiting, "aborted: the file"));
  // Its late signature starts nothing.
  pending[0](true, "{}", "S");
  CHECK(host.transport->starts.empty());
}

TEST_CASE("a refused file endpoint is added turned off", "[scriptnet][cloud]")
{
  Host host;
  CloudEndpoint bad;
  bad.baseUrl = "https://cloud.example.com";
  bad.namespaceId = "ns/../other";
  std::string error;
  CloudEndpointId id = addCloudEndpoint(std::move(bad), &error);
  CHECK(id != 0);
  CHECK_FALSE(error.empty());
  auto result = host.sendFrom(kOwner + 1, id, "GET", "/v1/app/data/a");
  poll();
  CHECK(refusedBy(result, "disabled:"));
  removeCloudEndpoint(id);
}

TEST_CASE(
    "allowedHosts governs plain fetches but not the host's endpoint",
    "[scriptnet][cloud]")
{
  Host host;
  setGeneralFetchEnabled(true);
  NetLimits limits;
  limits.allowedHosts = {"api.example.com"};
  setLimits(limits);

  auto cloud = host.send("GET", "/v1/players/me/data/save");
  REQUIRE(host.transport->starts.size() == 1);
  CHECK(host.sent().url == std::string(kBase) + "/players/me/data/save");
  host.answer(200, "{}");
  CHECK(cloud->status == 200);

  auto other = make_rcp<Result>();
  HttpRequest request;
  request.url = "https://other.example.com/";
  other->id = fetch(kOwner, std::move(request), other);
  poll();
  CHECK(refusedBy(other, "policy: "));
  CHECK(host.transport->starts.size() == 1);
}

TEST_CASE(
    "a hello answer past the size limit keeps no token, and the next hello "
    "may go",
    "[scriptnet][cloud]")
{
  Host host;
  // Only a transport that reports in steps leaves the limit to scriptnet.
  if (!g_transportSteps)
  {
    return;
  }
  NetLimits limits;
  limits.maxResponseBodyBytes = 8;
  setLimits(limits);
  auto said = host.hello();
  host.answer(200, "{\"token\":\"tok.A\",\"player_id\":\"p_one\"}");
  CHECK(refusedBy(said, "tooLarge: "));
  setLimits(NetLimits());
  CHECK(host.session().rfind("{\"hello\":null,", 0) == 0);
  auto next = host.hello();
  host.answer(200, "{\"token\":\"tok.A\"}");
  CHECK(next->status == 200);
}

TEST_CASE(
    "only requests to the host's endpoint are marked as its choice",
    "[scriptnet][cloud]")
{
  Host host;
  setGeneralFetchEnabled(true);
  host.sayHello();
  host.send("GET", "/v1/app/data/a");
  // The challenge, the hello and the request itself.
  REQUIRE(host.transport->starts.size() == 3);
  for (const Transport::Start& start : host.transport->starts)
  {
    CHECK(start.request.hostChosen);
  }
  host.answer(200, "{}");

  // A script's own request never carries the mark, whatever it set.
  auto result = make_rcp<Result>();
  HttpRequest request;
  request.url = "https://example.com/";
  request.hostChosen = true;
  result->id = fetch(kOwner, std::move(request), result);
  poll();
  REQUIRE(host.transport->starts.size() == 4);
  CHECK_FALSE(host.sent().hostChosen);
}

TEST_CASE(
    "a Rive Cloud address is taken only in the zone of the host's own",
    "[scriptnet][cloud]")
{
  const std::string base = "https://cloud.uat.rive.app";
  for (const char* url : {
           "https://usw1.cloud.uat.rive.app",
           "https://euc1.cloud.uat.rive.app",
           "https://cloud.uat.rive.app",
           "https://USW1.Cloud.UAT.rive.app",
       })
  {
    CAPTURE(url);
    CHECK(cloudAddressAllowed(base, url));
  }
  for (const char* url : {
           "",
           "usw1.cloud.uat.rive.app",
           "http://usw1.cloud.uat.rive.app",
           "https://usw1.cloud.uat.rive.app:8443",
           "https://usw1.cloud.uat.rive.app/",
           "https://usw1.cloud.uat.rive.app/v1",
           "https://usw1.cloud.uat.rive.app?x",
           "https://user@usw1.cloud.uat.rive.app",
           "https://a.b.cloud.uat.rive.app",
           "https://.cloud.uat.rive.app",
           "https://xcloud.uat.rive.app",
           "https://uat.rive.app",
           "https://api.uat.rive.app",
           "https://usw1.cloud.uat.rive.app.evil.example",
           "https://a%2eb.cloud.uat.rive.app",
           "https://usw1|other.cloud.uat.rive.app",
           "https://usw1_x.cloud.uat.rive.app",
           "https://-usw1.cloud.uat.rive.app",
           "https://usw1-.cloud.uat.rive.app",
           "https://evil.example",
           "https://cloud.rive.app",
           "http://127.0.0.1:8700",
       })
  {
    CAPTURE(url);
    CHECK_FALSE(cloudAddressAllowed(base, url));
  }
  // A default port named or left out is the same port.
  CHECK(cloudAddressAllowed(
      "https://cloud.uat.rive.app:443",
      "https://usw1.cloud.uat.rive.app"));
  CHECK(cloudAddressAllowed(
      "https://cloud.uat.rive.app",
      "https://usw1.cloud.uat.rive.app:443"));
  // Ports must match, as the scheme must.
  CHECK(cloudAddressAllowed(
      "https://cloud.example.test:8443",
      "https://usw1.cloud.example.test:8443"));
  CHECK_FALSE(cloudAddressAllowed(
      "https://cloud.example.test:8443",
      "https://usw1.cloud.example.test"));

  // On this machine, for local development, any address on this machine.
  for (const char* local : {"http://127.0.0.1:8700", "http://localhost:8700/"})
  {
    CAPTURE(local);
    CHECK(cloudAddressAllowed(local, "http://127.0.0.1:8701"));
    CHECK(cloudAddressAllowed(local, "http://localhost:9000"));
    CHECK(cloudAddressAllowed(local, "http://[::1]:8700"));
    CHECK_FALSE(cloudAddressAllowed(local, "http://10.0.0.1:8700"));
    CHECK_FALSE(cloudAddressAllowed(local, "https://usw1.cloud.rive.app"));
  }
  // An address by number has no zone under it.
  CHECK(cloudAddressAllowed("http://10.0.0.5:8700", "http://10.0.0.5:8700"));
  CHECK_FALSE(
      cloudAddressAllowed("http://10.0.0.5:8700", "http://a.10.0.0.5:8700"));
}

namespace
{
const char* kHomeHello =
    "{\"token\":\"tok.A\",\"player_id\":\"p_one\",\"home\":\"usw1\","
    "\"regions\":{\"euc1\":\"https://euc1.cloud.uat.rive.app\","
    "\"usw1\":\"https://usw1.cloud.uat.rive.app\"}}";
} // namespace

TEST_CASE(
    "calls follow the home region a hello names, and the host hears of it",
    "[scriptnet][cloud]")
{
  Host host;
  host.cloudAt("https://cloud.uat.rive.app");
  const std::string first = "https://cloud.uat.rive.app/v1/ns/ns_test";
  const std::string home = "https://usw1.cloud.uat.rive.app/v1/ns/ns_test";
  host.send("POST", "/v1/hello/challenge");
  CHECK(host.sent().url == first + "/hello/challenge");
  host.answer(200, "{\"challenge\":\"v1.abc\"}");
  auto save = host.send("PUT", "/v1/players/me/data/save", "{\"value\":1}");
  size_t early = host.next++;
  host.hello();
  CHECK(host.sent().url == first + "/hello");
  host.answer(200, kHomeHello);
  // The host hears of it from poll(), to start there next time.
  CHECK(
      host.homes ==
      std::vector<std::string>{"https://usw1.cloud.uat.rive.app"});
  // The call made before the hello keeps the address it was made for.
  CHECK(
      host.transport->starts[early].request.url ==
      first + "/players/me/data/save");
  host.answerAt(early, 401, "{}");
  CHECK(save->status == 401);

  auto next = host.send("GET", "/v1/players/me/data/save");
  CHECK(host.sent().url == home + "/players/me/data/save");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A");
  host.answer(200, "{}");
  CHECK(next->status == 200);

  // A later hello there that names the same home changes nothing.
  host.send("POST", "/v1/hello/challenge");
  CHECK(host.sent().url == home + "/hello/challenge");
  host.answer(200, "{\"challenge\":\"v1.def\"}");
  host.hello("", "v1.def");
  CHECK(host.sent().url == home + "/hello");
  host.answer(
      200,
      "{\"token\":\"tok.B\",\"player_id\":\"p_one\",\"home\":\"usw1\","
      "\"regions\":{\"usw1\":\"https://usw1.cloud.uat.rive.app\"}}");
  CHECK(host.homes.size() == 1);
  host.send("GET", "/v1/players/me/data/save");
  CHECK(host.sent().url == home + "/players/me/data/save");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.B");
  host.failUnanswered();
}

TEST_CASE(
    "a home named for an endpoint replaced before poll() reaches no host",
    "[scriptnet][cloud]")
{
  Host host;
  host.cloudAt("https://cloud.uat.rive.app");
  host.hello();
  // Answered without a poll, then the endpoint is replaced before one.
  HttpResponse hello;
  hello.status = 200;
  const std::string body = kHomeHello;
  hello.body.assign(body.begin(), body.end());
  hello.url = host.sent().url;
  complete(host.transport->starts[host.next++].id, std::move(hello));
  host.cloudAt("https://cloud.rive.app");
  poll();
  CHECK(host.homes.empty());
}

TEST_CASE(
    "a home not yet told to the host is pending work, so the host polls "
    "for it",
    "[scriptnet][cloud]")
{
  Host host;
  host.cloudAt("https://cloud.uat.rive.app");
  auto said = host.hello();
  HttpResponse hello;
  hello.status = 200;
  const std::string body = kHomeHello;
  hello.body.assign(body.begin(), body.end());
  hello.url = host.sent().url;
  complete(host.transport->starts[host.next++].id, std::move(hello));
  // The script gives up before it hears, so nothing else is pending.
  cancel(said->id);
  CHECK(hasPendingWork());
  poll();
  CHECK(
      host.homes ==
      std::vector<std::string>{"https://usw1.cloud.uat.rive.app"});
  CHECK_FALSE(hasPendingWork());
}

TEST_CASE(
    "a home outside the host's zone is never followed, so the token stays",
    "[scriptnet][cloud]")
{
  Host host;
  const std::string first = "https://cloud.uat.rive.app/v1/ns/ns_test";
  for (const char* hostile : {
           "https://evil.example",
           "http://usw1.cloud.uat.rive.app",
           "https://usw1.cloud.uat.rive.app.evil.example",
           "https://a.b.cloud.uat.rive.app",
           "https://usw1.cloud.uat.rive.app/steal",
       })
  {
    CAPTURE(hostile);
    host.cloudAt("https://cloud.uat.rive.app");
    host.hello();
    host.answer(
        200,
        std::string("{\"token\":\"tok.A\",\"player_id\":\"p_one\","
                    "\"home\":\"usw1\",\"regions\":{\"usw1\":\"") +
            hostile + "\"}}");
    auto after = host.send("GET", "/v1/players/me/data/save");
    CHECK(host.sent().url == first + "/players/me/data/save");
    host.answer(200, "{}");
    CHECK(after->status == 200);
  }
  CHECK(host.homes.empty());
  for (const auto& start : host.transport->starts)
  {
    CHECK(start.request.url.rfind("https://cloud.uat.rive.app/", 0) == 0);
  }
}

TEST_CASE(
    "a home kept from an earlier run is where calls start, when it is in "
    "the zone",
    "[scriptnet][cloud]")
{
  Host host;
  const std::string base = "https://cloud.uat.rive.app/v1/ns/ns_test";
  host.cloudAt("https://cloud.uat.rive.app", "https://usw1.cloud.uat.rive.app");
  auto asked = host.send("POST", "/v1/hello/challenge");
  CHECK(
      host.sent().url ==
      "https://usw1.cloud.uat.rive.app/v1/ns/ns_test/hello/challenge");

  // A home that no longer answers costs one failed challenge: the next goes
  // to the host's own address, whose hello names the home again.
  host.failNext("could not connect");
  CHECK(asked->settled);
  host.send("POST", "/v1/hello/challenge");
  CHECK(host.sent().url == base + "/hello/challenge");
  host.answer(200, "{\"challenge\":\"v1.abc\"}");

  // A hello the home refuses does the same.
  host.cloudAt("https://cloud.uat.rive.app", "https://usw1.cloud.uat.rive.app");
  host.hello();
  CHECK(
      host.sent().url == "https://usw1.cloud.uat.rive.app/v1/ns/ns_test/hello");
  host.answer(502, "Bad Gateway");
  host.send("GET", "/v1/players/me/data/save");
  CHECK(host.sent().url == base + "/players/me/data/save");
  host.answer(401, "{}");

  // One outside the zone, as a tampered store might hold, is ignored.
  host.cloudAt("https://cloud.uat.rive.app", "https://evil.example");
  host.send("POST", "/v1/hello/challenge");
  CHECK(host.sent().url == base + "/hello/challenge");
  host.failUnanswered();
}

// Signing in with an account: the platform brings back a credential, which
// the host keeps and adds to the next hello, so a script never holds it.
TEST_CASE(
    "a sign-in's credential waits for the next hello, which carries it in "
    "place of the token",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  auto started = host.signIn();
  CHECK(host.signIns == std::vector<std::string>{"rive"});
  // Nothing went out: the platform does its part.
  CHECK_FALSE(started->settled);
  host.platformAnswers(true, kRiveCredential);
  CHECK(started->status == 200);
  CHECK(started->body == "{\"pending\":true}");
  CHECK(host.session().find("\"sign_in_pending\":true") != std::string::npos);

  host.next = host.transport->starts.size();
  auto said = host.sayHelloWith(
      "{\"token\":\"tok.B\",\"player_id\":\"p_acc\",\"tier\":\"rive\","
      "\"identity\":{\"provider\":\"rive\",\"result\":\"linked\"}}");
  CHECK(
      host.helloSent == std::string("{\"challenge\":\"v1.abc\",") + kDevice +
                            ",\"credential\":" + kRiveCredential + "}");
  CHECK(
      said->body == "{\"player_id\":\"p_acc\",\"tier\":\"rive\",\"identity\":"
                    "{\"provider\":\"rive\",\"result\":\"linked\"}}");
  // Spent: the next hello names the token again.
  CHECK(
      host.session() ==
      "{\"hello\":{\"player_id\":\"p_acc\",\"tier\":\"rive\",\"identity\":{"
      "\"provider\":\"rive\",\"result\":\"linked\"}},\"identity\":{"
      "\"provider\":\"rive\",\"result\":\"linked\"},\"sign_in_pending\":"
      "false}");
  host.hello("", "v1.def");
  CHECK(
      text(host.sent()).find("\"known_token\":\"tok.B\"") != std::string::npos);
  host.failUnanswered();
}

TEST_CASE(
    "a page that comes back with a credential carries it in its first hello",
    "[scriptnet][cloud]")
{
  Host host;
  host.cameBack(kRiveCredential);
  CHECK(host.session().find("\"sign_in_pending\":true") != std::string::npos);
  host.sayHelloWith(
      "{\"token\":\"tok.A\",\"identity\":{\"provider\":\"rive\",\"result\":"
      "\"switched\"}}");
  CHECK(host.helloSent.find(kRiveCredential) != std::string::npos);

  // A page the player sent back with a no has nothing to send: the refusal
  // is the sign-in's result.
  host.cameBack("{\"provider\":\"rive\",\"error\":\"access_denied\"}");
  CHECK(
      host.session() ==
      "{\"hello\":null,\"identity\":{\"provider\":\"rive\",\"result\":"
      "\"error\",\"error\":\"access_denied\"},\"sign_in_pending\":false}");
  host.sayHello();
  CHECK(host.helloSent.find("credential") == std::string::npos);
}

TEST_CASE(
    "a hello answered without an identity still settles the sign-in",
    "[scriptnet][cloud]")
{
  Host host;
  host.cameBack(kRiveCredential);
  // An engine from before Sign in with Rive.
  host.sayHelloWith("{\"token\":\"tok.A\",\"player_id\":\"p_one\"}");
  CHECK(
      host.session().find("\"identity\":{\"provider\":\"rive\",\"result\":"
                          "\"error\",\"error\":\"no_identity\"") !=
      std::string::npos);
}

TEST_CASE(
    "a credential the engine could not check waits for the next hello; "
    "a refused one is spent",
    "[scriptnet][cloud]")
{
  Host host;
  host.cameBack(kRiveCredential);
  auto busy = host.hello();
  host.answer(
      503,
      "{\"error\":\"sign_in_unavailable\",\"message\":\"try again\"}");
  CHECK(busy->status == 503);
  CHECK(host.session().find("\"sign_in_pending\":true") != std::string::npos);
  CHECK(host.session().find("\"identity\":null") != std::string::npos);

  // A challenge the engine refused before it read the credential spends
  // nothing either.
  auto stale = host.hello("", "v1.old");
  host.answer(
      401,
      "{\"error\":\"challenge_invalid\",\"message\":\"expired\","
      "\"challenge\":\"v1.new\"}");
  CHECK(stale->status == 401);
  CHECK(host.session().find("\"sign_in_pending\":true") != std::string::npos);

  auto refused = host.hello("", "v1.def");
  CHECK(text(host.sent()).find(kRiveCredential) != std::string::npos);
  host.answer(400, "{\"error\":\"invalid_code\",\"message\":\"spent\"}");
  CHECK(refused->status == 400);
  CHECK(
      host.session() ==
      "{\"hello\":null,\"identity\":{\"provider\":\"rive\",\"result\":"
      "\"error\",\"error\":\"invalid_code\",\"message\":\"spent\"},"
      "\"sign_in_pending\":false}");
  host.hello("", "v1.ghi");
  CHECK(text(host.sent()).find("credential") == std::string::npos);
  host.failUnanswered();
}

TEST_CASE(
    "a sign-in the platform refuses, fails or cannot start is answered by "
    "the host",
    "[scriptnet][cloud]")
{
  Host host;
  auto said = host.signIn();
  host.platformAnswers(
      true,
      "{\"provider\":\"rive\",\"error\":\"access_denied\"}");
  CHECK(said->status == 200);
  CHECK(
      said->body == "{\"identity\":{\"provider\":\"rive\",\"result\":\"error\","
                    "\"error\":\"access_denied\"}}");
  CHECK(host.session().find("\"sign_in_pending\":false") != std::string::npos);

  auto failed = host.signIn();
  host.platformAnswers(false, "the window was closed");
  CHECK(failed->status == 400);
  CHECK(failed->body.find("sign_in_failed") != std::string::npos);
  CHECK(failed->body.find("the window was closed") != std::string::npos);

  auto garbled = host.signIn();
  host.platformAnswers(true, "not json");
  CHECK(garbled->status == 400);

  // A second sign-in while one's credential waits is refused, and the first
  // stays.
  auto first = host.signIn();
  host.platformAnswers(true, kRiveCredential);
  auto second = host.signIn();
  host.platformAnswers(
      true,
      "{\"provider\":\"rive\",\"code\":\"c2\",\"code_verifier\":\"v2\"}");
  CHECK(second->status == 409);
  CHECK(second->body.find("sign_in_pending") != std::string::npos);
  host.hello();
  CHECK(text(host.sent()).find(kRiveCredential) != std::string::npos);
  host.failUnanswered();

  // A host that cannot sign in answers 501.
  host.moveTo("http://127.0.0.1:8700", "ns_test");
  auto unsupported = host.signIn();
  poll();
  CHECK(unsupported->status == 501);
  CHECK(
      unsupported->body.find("this host cannot sign in") != std::string::npos);
}

TEST_CASE(
    "a conflict's ticket stays with the host, and only a resolve's hello "
    "carries it",
    "[scriptnet][cloud]")
{
  Host host;
  host.conflicted();
  CHECK(
      host.session().find("\"identity\":{\"provider\":\"rive\",\"result\":"
                          "\"link_conflict\",\"account_player\":\"p_acc\","
                          "\"account_name\":\"Ada\"}") != std::string::npos);
  // A plain hello names the token.
  host.hello("", "v1.def");
  CHECK(text(host.sent()).find("lt.ONE_1") == std::string::npos);
  host.answer(200, "{\"token\":\"tok.B\"}");

  auto resolved = host.hello(
      ",\"on_conflict\":\"use_account\",\"resolve\":true",
      "v1.ghi");
  CHECK(
      text(host.sent()) ==
      std::string(
          "{\"challenge\":\"v1.ghi\",\"on_conflict\":\"use_account\",") +
          kDevice +
          ",\"credential\":{\"provider\":\"link_ticket\",\"ticket\":"
          "\"lt.ONE_1\"}}");
  host.answer(
      200,
      "{\"token\":\"tok.C\",\"player_id\":\"p_acc\",\"tier\":\"rive\","
      "\"identity\":{\"provider\":\"rive\",\"result\":\"switched\"}}");
  CHECK(resolved->status == 200);

  // Resolved: nothing is left to resolve.
  auto again = host.hello(",\"resolve\":true", "v1.jkl");
  poll();
  CHECK(again->status == 409);
  CHECK(again->body.find("no_conflict") != std::string::npos);
}

TEST_CASE(
    "a resolve the engine refuses ends the conflict; one it could not check "
    "may go again",
    "[scriptnet][cloud]")
{
  Host host;
  host.conflicted();
  auto busy = host.hello(",\"resolve\":true", "v1.a");
  host.answer(503, "{\"error\":\"unavailable\"}");
  CHECK(busy->status == 503);
  auto refused = host.hello(",\"resolve\":true", "v1.b");
  CHECK(text(host.sent()).find("lt.ONE_1") != std::string::npos);
  host.answer(409, "{\"error\":\"link_ticket_expired\"}");
  CHECK(refused->status == 409);
  CHECK(
      host.session().find("\"error\":\"link_ticket_expired\"") !=
      std::string::npos);
  auto none = host.hello(",\"resolve\":true", "v1.c");
  poll();
  CHECK(none->body.find("no_conflict") != std::string::npos);
}

TEST_CASE(
    "a resolve while a sign-in's credential waits is refused",
    "[scriptnet][cloud]")
{
  Host host;
  host.conflicted();
  host.signIn();
  host.platformAnswers(true, kRiveCredential);
  auto resolve = host.hello(",\"resolve\":true");
  poll();
  CHECK(resolve->status == 409);
  CHECK(resolve->body.find("resolve_pending") != std::string::npos);
}

TEST_CASE(
    "a sign-in the engine cannot give this device forgets the device key",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  host.signIn();
  host.platformAnswers(true, kRiveCredential);
  auto said = host.hello("", "v1.def");
  host.answer(
      409,
      "{\"error\":\"device_linked_elsewhere\",\"message\":\"another "
      "account\"}");
  CHECK(said->status == 409);
  CHECK(host.forgets == 1);
  // A new key is a new player: the old token goes with the old key, and the
  // sign-in's result says why.
  std::string held = host.session();
  CHECK(held.rfind("{\"hello\":null,", 0) == 0);
  CHECK(
      held.find("\"error\":\"device_linked_elsewhere\",\"message\":"
                "\"another account\"") != std::string::npos);
  host.next = host.transport->starts.size();
  host.hello("", "v1.ghi");
  CHECK(
      text(host.sent()) ==
      std::string("{\"challenge\":\"v1.ghi\",") + kDevice + "}");
  host.failUnanswered();
}

TEST_CASE(
    "sign-out reaches the engine with the token and forgets a device that "
    "followed an account",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHelloWith(
      "{\"token\":\"tok.A\",\"player_id\":\"p_acc\",\"tier\":\"rive\"}");
  auto out = host.send("POST", "/v1/identity/sign-out", "{}");
  CHECK(host.sent().url == std::string(kBase) + "/identity/sign-out");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A");
  // As the engine answers a sign-out sent again after the first one's answer
  // was lost.
  host.answer(200, "{\"signed_out\":true,\"was_linked\":false}");
  CHECK(out->status == 200);
  CHECK(host.forgets == 1);
  CHECK(host.session().rfind("{\"hello\":null,", 0) == 0);
  host.send("GET", "/v1/app/data/a");
  CHECK(header(host.sent(), "authorization").empty());
  host.failUnanswered();
}

TEST_CASE(
    "a device that never followed an account keeps its key when it signs out",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  host.send("POST", "/v1/identity/sign-out", "{}");
  host.answer(200, "{\"signed_out\":true,\"was_linked\":false}");
  CHECK(host.forgets == 0);
  host.send("GET", "/v1/app/data/a");
  CHECK(header(host.sent(), "authorization") == "Bearer tok.A");

  // One the engine says was linked is forgotten.
  host.answer(200, "{}");
  host.send("POST", "/v1/identity/sign-out", "{}");
  host.answer(200, "{\"signed_out\":true,\"was_linked\":true}");
  CHECK(host.forgets == 1);
}

TEST_CASE(
    "a hello still out when the engine accepts a sign-out keeps no token",
    "[scriptnet][cloud]")
{
  Host host;
  host.sayHello("tok.A");
  host.send("POST", "/v1/identity/sign-out", "{}");
  size_t signOut = host.next++;
  auto stale = host.hello("", "v1.old");
  size_t old = host.next++;
  host.answerAt(signOut, 200, "{\"signed_out\":true,\"was_linked\":true}");
  CHECK(host.forgets == 1);
  host.answerAt(old, 200, "{\"token\":\"tok.OLD\",\"player_id\":\"p_one\"}");
  CHECK(stale->status == 200);
  CHECK(stale->body == "{\"player_id\":\"p_one\"}");
  CHECK(host.session().rfind("{\"hello\":null,", 0) == 0);
  host.send("GET", "/v1/app/data/a");
  CHECK(header(host.sent(), "authorization").empty());
  host.failUnanswered();
}

TEST_CASE("other identity paths are refused", "[scriptnet][cloud]")
{
  Host host;
  for (auto [method, path, body] :
       std::vector<std::tuple<const char*, const char*, const char*>>{
           {"GET", "/v1/identity/links", ""},
           {"GET", "/v1/identity/last", ""},
           {"GET", "/v1/identity/providers", ""},
           {"GET", "/v1/identity", ""},
           {"POST", "/v1/identity/sign-in", "{}"},
           {"POST", "/v1/identity/sign-in", "{\"provider\":1}"},
           {"POST", "/v1/identity/resolve", "{\"keep\":\"device\"}"},
           {"GET", "/v1/identity/sign-out", ""},
           {"POST", "/v1/identity/sign%2Dout", ""},
       })
  {
    CAPTURE(method, path);
    auto refused = host.send(method, path, body);
    poll();
    CHECK(refusedBy(refused, "policy: under /v1/identity"));
  }
  CHECK(host.transport->starts.empty());
  CHECK(host.signIns.empty());
}

#endif // WITH_RIVE_SCRIPTNET
