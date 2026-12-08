/*
 * Copyright 2026 Rive
 */

#ifdef WITH_RIVE_SCRIPTNET

#include "rive/scriptnet/socket.hpp"

#import <Foundation/Foundation.h>

#include <cerrno>
#include <memory>
#include <mutex>
#include <string>

// A script's WebSocket on Apple platforms, over URLSessionWebSocketTask. Like
// scriptnet's provider, the session is ephemeral and carries no cookies,
// credentials or cache.

using namespace rive::scriptnet;

namespace
{
// How long a close waits for queued sends to be written.
constexpr int64_t kCloseWaitNs = 1000000000;

// Bytes sent and not yet written, shared with the sends' completions.
struct SendQueue
{
  std::mutex mutex;
  size_t pendingBytes = 0;
  // A close asked for while sends were still queued. Cancelling the task then
  // would drop them and the close frame with them, so it waits for the last
  // send to be written. Held as id: the task's class is newer than some
  // deployment targets.
  id closingTask = nil;
  NSURLSession* closingSession = nil;
  NSInteger closingCode = 0;

  size_t pending()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return pendingBytes;
  }

  // Sends the waiting close once nothing is queued, or now with `force`.
  void flushClose(bool force)
  {
    id task;
    NSURLSession* session;
    NSInteger code;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (closingTask == nil || (!force && pendingBytes > 0))
      {
        return;
      }
      task = closingTask;
      session = closingSession;
      code = closingCode;
      closingTask = nil;
      closingSession = nil;
    }
    if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *))
    {
      [(NSURLSessionWebSocketTask*)task
          cancelWithCloseCode:(NSURLSessionWebSocketCloseCode)code
                       reason:nil];
    }
    [session finishTasksAndInvalidate];
  }
};
} // namespace

API_AVAILABLE(macos(10.15), ios(13.0), tvos(13.0))
@interface RiveScriptSocketDelegate : NSObject <NSURLSessionWebSocketDelegate>
- (instancetype)initWithInbox:(std::shared_ptr<SocketInbox>)inbox;
- (void)receiveFrom:(NSURLSessionWebSocketTask*)task;
@end

@implementation RiveScriptSocketDelegate
{
  std::shared_ptr<SocketInbox> _inbox;
}

- (instancetype)initWithInbox:(std::shared_ptr<SocketInbox>)inbox
{
  if ((self = [super init]))
  {
    _inbox = std::move(inbox);
  }
  return self;
}

- (void)URLSession:(NSURLSession*)session
          webSocketTask:(NSURLSessionWebSocketTask*)task
    didOpenWithProtocol:(NSString*)protocol
{
  _inbox->opened();
  [self receiveFrom:task];
}

- (void)URLSession:(NSURLSession*)session
       webSocketTask:(NSURLSessionWebSocketTask*)task
    didCloseWithCode:(NSURLSessionWebSocketCloseCode)closeCode
              reason:(NSData*)reason
{
  uint16_t code = static_cast<uint16_t>(closeCode);
  // A code the platform has no name for (1012, 1013) arrives without its own
  // code, the whole close payload, code first, as the reason.
  if ((closeCode == NSURLSessionWebSocketCloseCodeNoStatusReceived ||
       closeCode == NSURLSessionWebSocketCloseCodeNormalClosure ||
       closeCode == NSURLSessionWebSocketCloseCodeInvalid) &&
      reason.length >= 2)
  {
    const uint8_t* bytes = static_cast<const uint8_t*>(reason.bytes);
    uint16_t raw = static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
    if (raw >= 1000 && raw <= 4999)
    {
      code = raw;
    }
  }
  _inbox->closed(code);
  [session finishTasksAndInvalidate];
}

// Never opened, or dropped without a close frame, which didCloseWithCode
// reports first.
- (void)URLSession:(NSURLSession*)session
                    task:(NSURLSessionTask*)task
    didCompleteWithError:(NSError*)error
{
  _inbox->closed(kSocketCloseAbnormal);
  [session finishTasksAndInvalidate];
}

// A redirect could lead off the address the host checked.
- (void)URLSession:(NSURLSession*)session
                          task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)response
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completionHandler
{
  completionHandler(nil);
}

// Server trust is checked as usual; every other challenge is refused, so no
// keychain identity or single sign-on answers for a script.
- (void)URLSession:(NSURLSession*)session
                   task:(NSURLSessionTask*)task
    didReceiveChallenge:(NSURLAuthenticationChallenge*)challenge
      completionHandler:
          (void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential*))
              completionHandler
{
  if ([challenge.protectionSpace.authenticationMethod
          isEqualToString:NSURLAuthenticationMethodServerTrust])
  {
    completionHandler(NSURLSessionAuthChallengePerformDefaultHandling, nil);
  }
  else
  {
    completionHandler(
        NSURLSessionAuthChallengeCancelAuthenticationChallenge, nil);
  }
}

- (void)receiveFrom:(NSURLSessionWebSocketTask*)task
{
  std::shared_ptr<SocketInbox> inbox = _inbox;
  __weak NSURLSessionWebSocketTask* weakTask = task;
  [task receiveMessageWithCompletionHandler:^(
            NSURLSessionWebSocketMessage* message, NSError* error) {
    NSURLSessionWebSocketTask* strongTask = weakTask;
    if (message == nil)
    {
      // A message over maximumMessageSize fails the receive with EMSGSIZE.
      // Any other close is reported by the delegate methods above.
      if ([error.domain isEqualToString:NSPOSIXErrorDomain] &&
          error.code == EMSGSIZE)
      {
        inbox->closed(kSocketCloseTooBig);
      }
      return;
    }
    NSData* data = message.type == NSURLSessionWebSocketMessageTypeData
                       ? message.data
                       : nil;
    if (data == nil)
    {
      inbox->closed(kSocketCloseUnsupported);
    }
    else if (inbox->received(
                 static_cast<const uint8_t*>(data.bytes), data.length))
    {
      if (strongTask != nil)
      {
        [self receiveFrom:strongTask];
      }
      return;
    }
    [strongTask
        cancelWithCloseCode:(NSURLSessionWebSocketCloseCode)inbox->closeCode()
                     reason:nil];
  }];
}
@end

namespace
{
class API_AVAILABLE(macos(10.15), ios(13.0), tvos(13.0)) AppleSocket final
    : public Socket
{
public:
  explicit AppleSocket(NSURL* url)
  {
    NSURLSessionConfiguration*
        config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    config.HTTPCookieStorage = nil;
    config.HTTPShouldSetCookies = NO;
    config.URLCredentialStorage = nil;
    config.URLCache = nil;
    config
        .requestCachePolicy = NSURLRequestReloadIgnoringLocalAndRemoteCacheData;
    config.timeoutIntervalForRequest = 15;

    NSOperationQueue* queue = [[NSOperationQueue alloc] init];
    queue.maxConcurrentOperationCount = 1;
    queue.name = @"rive.script.websocket";
    m_session = [NSURLSession
        sessionWithConfiguration:config
                        delegate:[[RiveScriptSocketDelegate alloc]
                                     initWithInbox:m_inbox]
                   delegateQueue:queue];
    m_task = [m_session webSocketTaskWithURL:url];
    m_task.maximumMessageSize = kSocketMaxMessageBytes;
    [m_task resume];
  }

  ~AppleSocket() override { close(kSocketCloseNormal); }

  void send(const uint8_t* data, size_t size) override
  {
    if (m_task == nil || m_inbox->state() != SocketState::open)
    {
      return;
    }
    std::shared_ptr<SendQueue> queue = m_queue;
    {
      std::lock_guard<std::mutex> lock(queue->mutex);
      queue->pendingBytes += size;
    }
    NSURLSessionWebSocketMessage* message = [[NSURLSessionWebSocketMessage
        alloc] initWithData:[NSData dataWithBytes:data length:size]];
    [m_task sendMessage:message
        completionHandler:^(NSError* error) {
          {
            std::lock_guard<std::mutex> lock(queue->mutex);
            queue->pendingBytes -= size;
          }
          queue->flushClose(false);
        }];
  }

  size_t buffered() const override { return m_queue->pending(); }

  void close(uint16_t code) override
  {
    if (m_task == nil)
    {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(m_queue->mutex);
      m_queue->closingTask = m_task;
      m_queue->closingSession = m_session;
      m_queue->closingCode = code;
    }
    m_inbox->closed(code);
    m_task = nil;
    m_session = nil;
    m_queue->flushClose(false);
    // A socket that never drains still closes.
    std::shared_ptr<SendQueue> queue = m_queue;
    dispatch_after(
        dispatch_time(DISPATCH_TIME_NOW, kCloseWaitNs),
        dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0),
        ^{
          queue->flushClose(true);
        });
  }

private:
  std::shared_ptr<SendQueue> m_queue = std::make_shared<SendQueue>();
  NSURLSession* m_session;
  NSURLSessionWebSocketTask* m_task;
};
} // namespace

namespace rive::scriptnet
{
std::unique_ptr<Socket> openPlatformSocket(const std::string& url)
{
  if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *))
  {
    NSString* text = [NSString stringWithUTF8String:url.c_str()];
    NSURL* address = text != nil ? [NSURL URLWithString:text] : nil;
    NSString* scheme = address.scheme.lowercaseString;
    // webSocketTaskWithURL: throws for any other.
    if ([scheme isEqualToString:@"ws"] || [scheme isEqualToString:@"wss"])
    {
      return std::make_unique<AppleSocket>(address);
    }
  }
  return nullptr;
}
} // namespace rive::scriptnet

#endif
